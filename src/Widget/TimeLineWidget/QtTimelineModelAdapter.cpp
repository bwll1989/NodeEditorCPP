// ============================================================================
//  QtTimelineModelAdapter.cpp —— Scene(微秒) ↔ QtTimeLine(帧) 适配层实现
//
//  装载策略（loadSceneToModel）：
//    * 用 beginResetModel/endResetModel 包全量重建——reset 语义下视图整体
//      刷新，无需逐行 beginInsertRows；内部索引（m_clipLocation/m_trackSet/
//      clipsByStart）统一经 rebuildIndex() 重建（基类 protected，适配器可调）；
//    * 每个片段 new AbstractClipModel 基类实例（控件允许基类实例化，绘制
//      data 均有默认实现），clipAnchor 记 ms clip id（回写定位锚点；2026-11-15 与备注名分离）、
//      setColor 按轨道类型区分；不使用插件 clip（无插件目录时
//      BasePluginLoader::createModelForType 返回空，属安全 no-op）。
//
//  回写策略（onClipGeometryChanged / syncModelToWorkScene）：
//    * 按 clipAnchor 定位工作副本 clip（对增删稳定）；写 start_us 与
//      duration_us（μs 同基直传，2026-11-10 微秒原生）；出点超过时间线
//      总时长时兜底拉长（与属性面板 applyPropertyToClip 同规则）；
//    * dirty_ 置位 + sceneEdited() 信号——状态栏提示"未下发"。
//
//  seek 节流：onSetPlayheadPos 只记 pending + 启动 80ms 单发定时器；
//  flushPendingSeek 发最后一次值。连续拖动时定时器持续再触发形成
//  "80ms 一发"的命令流，松手后 ≤80ms 内最终位置必达。
// ============================================================================

#include "QtTimelineModelAdapter.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument> // OSC drag → Control：control_messages JSON 构造
#include <QMetaMethod>   // Curve 播放回显：panel_refs_ 区块按名 invoke（插件边界）
#include <QThread>       // CONC-3：DirectConnection 槽的 GUI 线程断言
#include <QDebug>

#include "SendScheduler.hpp" // ms::PlaybackSendScheduler（时敏发送快照构建）
#include "Common/AppConfig/ConstantDefines.h" // MEDIA_LIBRARY_STORAGE_DIR（Artnet .dmx 拖入相对路径归约）
#include <QDir>
#include <QFileInfo>

// 片段属性面板（素材绑定 + 画布变换；附加进库组合面板）
// 【2026-11-13 片段插件化】通用面板/Tween 合并区迁 Common/ClipPanelBase.dll；
// 片段专属编辑区（Text/Live）随各自片段插件走（src/Clips/，经
// ClipPlugInterface::createPropertySection 工厂加载）——本文件不再持有
// 任何具体片段 UI 类型，片段 UI 改动只重编对应 .plugin。
#include "Common/ClipPanelBase/ClipPropertyPanel.hpp"
#include "Common/ClipPanelBase/TweenSection.hpp" // Tween 关键帧动画区（2026-11-05，全类型片段追加）

// 媒体类型插件（src/Clips/<Type>/）：纯磁盘驱动（2026-11-13 用户定案
// 「片段与内核彻底解耦」）——插件头不再编进主程序，内置兜底表已删；
// 类型表完全来自 plugin/*.plugin 磁盘扫描，没有 .plugin 文件 = 类型不存在
// （Add Track 菜单不露项、Add Item 落空）。基类 SceneClipModel 在 BaseClass.dll。
#include "SceneClipModel.hpp"

#include "model/ClipSectionContext.hpp" // 片段专属区工厂载荷（Clip/Scene/回调）
#include "ControlMessages.hpp"          // Control 触发引擎（ms::fireControlMessages）
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp" // Gate 门控命令（/timeline/master/gate）
#include "Common/Devices/StatusContainer/StatusContainer.h" // Condition 条件求值（last/contains，2026-12-24）
#include <QJSEngine>     // Condition JS 表达式求值（2026-12-24 条件=JS 表达式）

// 场景下发/素材同步编排（publishScene/syncMedia，2026-11-16 收编）
#include "MsRuntimeBridge.hpp"
#include "TimelineAudioBusHost.hpp" // 下发伴随副作用：音频 bus 场景快照

#include <QDialog>
#include <QFileInfo>
#include <QVBoxLayout>
#include <QElapsedTimer>
#include "FramelessDialog/FramelessDialog.hpp" // 片段属性弹窗宿主（统一无边框风格）

#include <algorithm>
#include <cmath>

#include "media/TextRasterizer.hpp" // 文本测量回填（onAddClip 自动素材）

namespace ms {

using us = std::int64_t;

namespace {

// ---------------------------------------------------------------------------
// Tween 关键帧镜像构建（2026-11-05，时间轴曲线编辑带）：ms::Clip.tweens
//（us 域）→ SceneClipModel 帧域镜像（TweenChannelDots）。通道/关键帧顺序
// 保持原序（镜像下标 = 工作副本下标，写回时据此定位工作副本键）。
//
// 值域（vmin/vmax，曲线带 0..1 归一化 ↔ 业务值的双向映射基准）：
//   * 基础 = 通道键值范围，上下各外扩 25%（曲线/标记不顶带边，且给拖拽
//     留出可见调节余量——拖不出带 = 拖不出值域）；
//   * 退化（单键或全同值，range≈0）：按属性给"合理呼吸步长"——
//     X/Y/W/H = max(100, 画布对应轴×25%)；旋转 = 45°；不透明度 = 0.25；
//   * 硬钳：不透明度最终收进 [0,1]（与 TweenEngine.resolveTransform 的
//     输出钳制同口径）；宽/高下限 0（负尺寸未定义）。
// ---------------------------------------------------------------------------
std::vector<TweenChannelDots> buildTweenDots(const Clip& c,
                                             double canvas_w,
                                             double canvas_h) {
    std::vector<TweenChannelDots> dots;
    dots.reserve(c.tweens.size());
    for (const auto& ch : c.tweens) {
        TweenChannelDots d;
        d.prop = static_cast<int>(ch.prop);
        d.keys.reserve(ch.keys.size());
        double vmin = 0.0, vmax = 0.0;
        bool has = false;
        for (const auto& k : ch.keys) {
            TweenKeyDot dot;
            // μs 直传（2026-11-10 微秒原生——镜像与工作副本同基，无换算层）
            dot.t_us   = static_cast<double>(k.t_us);
            dot.value  = k.v0; // v0 分量（标量值/向量第一分量）
            dot.interp = static_cast<int>(k.interp);
            if (!has) { vmin = vmax = k.v0; has = true; }
            else {
                vmin = std::min(vmin, k.v0);
                vmax = std::max(vmax, k.v0);
            }
            d.keys.push_back(dot);
        }
        // 值域：键值范围外扩 25%；退化时按属性步长（呼吸空间）
        const double range = vmax - vmin;
        if (range < 1e-9) {
            double step = 1.0;
            switch (d.prop) {
                case 1: // 位置（v0=X 横移）
                    step = std::max(100.0, canvas_w * 0.25);
                    break;
                case 2: // 尺寸（v0=W）
                    step = std::max(100.0, canvas_w * 0.25);
                    break;
                case 3: step = 45.0;  break;  // 旋转（度）
                case 4: step = 0.25;  break;  // 不透明度
                case 5: step = 10.0;  break;  // Z 层级
                case 6: case 7: case 8: case 9: // 角点位移（画布 px）
                    step = 100.0;
                    break;
                case 17: step = 0.25; break; // RGB 增益（倍率，2026-11-20）
                case 18: step = 0.25; break; // Gamma 伽马指数
                default: break;
            }
            vmin -= step;
            vmax += step;
        } else {
            const double pad = range * 0.25;
            vmin -= pad;
            vmax += pad;
        }
        // 属性硬钳（与解算端语义对齐）
        if (d.prop == 4) { // 不透明度 [0,1]
            vmin = std::max(0.0, vmin);
            vmax = std::min(1.0, vmax);
            if (vmax - vmin < 1e-9) { vmin = 0.0; vmax = 1.0; } // 退化兜底
        }
        if (d.prop == 17) { // RGB 增益 [0,2]（2026-11-20）
            vmin = std::max(0.0, vmin);
            vmax = std::min(2.0, vmax);
        }
        if (d.prop == 18) { // Gamma [0.1,4]（下限防 pow 指数发散）
            vmin = std::max(0.1, vmin);
            vmax = std::min(4.0, vmax);
        }
        if (d.prop == 2) // 尺寸下限 0（负尺寸未定义）
            vmin = std::max(0.0, vmin);
        d.vmin = vmin;
        d.vmax = vmax;
        dots.push_back(std::move(d));
    }
    return dots;
}

} // namespace

// ---------------------------------------------------------------------------
// 时间基准：μs 原生（2026-11-10 路线 C）——库模型与 Scene 权威域同基，
// 原 framesToUs/usToFrames（PAL 25fps 双向换算镜像）已整体退役。
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 构造：seek 节流定时器（单发模式）+ 进程内轨道类型表
// （构造实现在文件尾"结构编辑"区块——与 WorkScenePluginLoader 定义同区）
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 工作副本挂接
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::attachWorkScene(Scene* work) {
    work_ = work;
}

// ---------------------------------------------------------------------------
// 颜色/类型映射：轨道资产类型 → 控件类型串与着色
// ---------------------------------------------------------------------------
QString QtTimelineModelAdapter::typeForKind(AssetKind kind) {
    switch (kind) {
        case AssetKind::Video: return "Video";
        case AssetKind::Image: return "Image";
        case AssetKind::Text:  return "Text";
        case AssetKind::Audio: return "Audio";
        case AssetKind::Live:  return "Live";
        case AssetKind::Control: return "Trigger"; // Control 更名 2026-12-07（旧轨 kind 提示映射新类型）
        case AssetKind::Artnet:  return "Artnet";
        case AssetKind::Mapping: return "Mapping";
        case AssetKind::TestPattern: return "TestPattern"; // 测试图（调试，2026-12-22）
        // 【2026-11-15 去类型化】无类型轨道返回空串（非 "Unknown"）——
        // TrackData.type 语义 = 类型提示，空 = 无提示；Add Item 回退路径
        // 只对旧场景（kind 非空）有意义
        default:               return QString();
    }
}

// （类型着色已归媒体插件：VideoClipModel 等构造时 setColor 自己的类型色）

// ---------------------------------------------------------------------------
// 全量装载：Scene → 模型（reset 语义，视图整体刷新）
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::loadSceneToModel(const Scene& scene) {
    // 非 undo 恢复的装载（首载/打开工程/程序化重灌）= 新的 undo 基线
    //（SceneHistory::setBase 拒绝会话中调用，安全）。恢复路径由
    // sceneUndo/sceneRedo 以 undoRestoring_ 绕过——恢复不得抹掉历史。
    if (!undoRestoring_) hist_.setBase(scene);
    loading_ = true; // 装载期间屏蔽 clip 信号回写（避免把自己刚写的值又写回）

    beginResetModel();
    // ---- 清空旧结构：reset 语义下直接释放并清容器（视图随后整体重建，
    //      不需要逐行 remove 通知；内部索引一并清）----
    for (TrackData* track : m_tracks) {
        if (!track) continue;
        for (AbstractClipModel* clip : track->clips) delete clip;
        track->clips.clear();
        delete track;
    }
    m_tracks.clear();
    m_clipLocation.clear();
    m_trackSet.clear();
    m_pendingGeometryClips.clear();

    // ---- 轨道与片段 ----
    // 工作副本与装载场景对齐（重载/首载同路径）；同指针时跳过（EditorWindow
    // 常以 scene_work_ 自身调用，避免无谓自拷贝）
    if (work_ && work_ != &scene) *work_ = scene;

    for (const auto& tr : scene.timeline.tracks) {
        auto* td = new TrackData;
        td->type = typeForKind(tr.kind); // 显示提示（去类型化后轨道 kind 仅 hint）
        td->name = tr.name.empty() ? QString::fromStdString(tr.id)
                                   : QString::fromStdString(tr.name);
        // 轨道音频 mute/solo 镜像（2026-11-25）：ms::Track → TrackData
        td->mute = tr.mute;
        td->solo = tr.solo;
        m_tracks.push_back(td);
        m_trackSet.insert(td);

        for (const auto& c : tr.clips) {
            // 片段模型经插件工厂创建（类型专属模型：VideoClipModel…，
            // 类型色由插件内定）；start 直传（μs 同基，2026-11-10 微秒原生）。
            // 【2026-11-15 轨道去类型化】片段类型 = Clip.type（唯一持久化
            // 事实）优先，空 = 旧文件按轨道 kind 提示推断（向后兼容）
            const QString clip_type =
                !QString::fromStdString(c.type).isEmpty()
                    ? QString::fromStdString(c.type) : td->type;
            const qint64 start_us = std::max<std::int64_t>(0, c.start_us);
            AbstractClipModel* clip = nullptr;
            if (auto* loader = getPluginLoader())
                clip = loader->createModelForType(clip_type, start_us);
            if (!clip) // 防御：类型未注册时退回基类骨架
                clip = new AbstractClipModel(start_us, clip_type);
            clip->setParent(this); // 生命周期统一挂适配器
            clip->setId(++m_clipNextId);          // 控件侧 id 只需唯一
            clip->setTimelineModel(this);
            clip->setTimeCodeType(getTimeCodeType()); // 与模型一致（PAL）
            // 【2026-11-15 锚点/备注名分离】锚点 = ms clip id（回写定位唯一
            // 依据，用户不可见）；备注名 = 场景装载的用户起名（可空）
            clip->setClipAnchor(QString::fromStdString(c.id));
            clip->setNoteName(QString::fromStdString(c.note));
            // ---- Live 轨片段素材缺失自愈（2026-11-09）------------------------
            // Add Item 漏绑 live_asset_id 期间（11-06~11-08）保存的场景里，
            // 实况片段 asset_id 为空 → 实况区不追加/实况写回断裂/display
            // 端无画面。装载时补建默认实况素材并回绑（与 Add Item 同默认
            // 值；素材 id 对既有素材表防重）。work_ 与 scene 同指针时二者
            // 同一实体（198 行仅异指针拷贝），索引对齐回绑两侧一致。
            std::string bound_asset = c.asset_id;
            if (clip_type == "Live" && bound_asset.empty() && work_) {
                Asset la;
                la.kind             = AssetKind::Live;
                la.live_source_name = "";  // 空 = 未选源（实况区选择）
                la.live_ingest      = 0;   // ndi
                la.live_latency     = 0;
                la.width            = 1280;
                la.height           = 720;
                la.id = uniqueAssetId("live");
                work_->assets.push_back(la);
                bound_asset = la.id;
                // 回绑工作副本侧（work_==&scene 时 c 即同一元素，无碍）
                for (auto& wt : work_->timeline.tracks)
                    for (auto& wc : wt.clips)
                        if (wc.id == c.id) { wc.asset_id = la.id; break; }
                std::fprintf(stderr,
                             "adapter: live clip %s asset missing (legacy unbound),"
                             "load self-heal rebuilt %s\n", c.id.c_str(), la.id.c_str());
                std::fflush(stderr);
            }
            // TestPattern 片段素材缺失自愈（2026-12-22，与 Live 同款防御）：
            // 手工编辑场景/历史中间态可能 asset_id 空——装载时补建默认
            // 测试图素材并回绑（与 Add Item 同默认值）
            if (clip_type == "TestPattern" && bound_asset.empty() && work_) {
                Asset pa;
                pa.kind          = AssetKind::TestPattern;
                pa.pattern_name  = "smpte";
                pa.width         = 1920;
                pa.height        = 1080;
                pa.id = uniqueAssetId("pattern");
                work_->assets.push_back(pa);
                bound_asset = pa.id;
                for (auto& wt : work_->timeline.tracks)
                    for (auto& wc : wt.clips)
                        if (wc.id == c.id) { wc.asset_id = pa.id; break; }
                std::fprintf(stderr,
                             "adapter: testpattern clip %s asset missing,"
                             "load self-heal rebuilt %s\n", c.id.c_str(), pa.id.c_str());
                std::fflush(stderr);
            }
            // 素材引用镜像进模型（画布渲染/属性对话框联动用）+
            // 片段自定义属性面板工厂（统一走 configureClipPanel：注入工厂 +
            // 非 SceneClipModel 的诊断留痕）
            if (auto* sc = dynamic_cast<SceneClipModel*>(clip)) {
                sc->setAssetId(QString::fromStdString(bound_asset));
                // Tween 关键帧镜像（时间轴曲线编辑带；装载即灌，μs 直传
                // + 值域计算需要画布尺寸）
                sc->setTweenChannels(buildTweenDots(c, scene.canvas_w,
                                                    scene.canvas_h));
                configureClipPanel(sc, c.id, clip_type); // 片段类型（跟片段走）
            }
            // 业务数据镜像（2026-11-15 片段移植）：clip_data → 模型（先于
            // setEnd——Artnet 自适应探测若改长，随后的持久化时长覆盖之，
            // 装载以工作副本为准）
            clip->setClipPayload(QString::fromStdString(c.clip_data));
            // 时长直传；不足 1μs 的片段钳到 1μs（零长片段无编辑意义）
            const qint64 end_us = c.start_us + c.duration_us;
            clip->setEnd(std::max(end_us, start_us + 1));
            watchClip(clip); // 建立模型内部几何监听（基类：dataChanged 队列）
            // 业务回写监听：片段被拖拽/面板改帧 → 工作副本同步 + dirty 置位
            //（与基类 watch 并行，二者订阅同一信号各司其职）
            connect(clip, &AbstractClipModel::timelinePositionChanged, this,
                    [this, clip](int) { onClipGeometryChanged(clip); });
            connect(clip, &AbstractClipModel::lengthChanged, this,
                    [this, clip](int) { onClipGeometryChanged(clip); });
            // ---- 外观回写（2026-11-15 备注名持久化）------------------------
            // 属性面板改备注名/颜色 → 工作副本 note 字段落盘 + 脏置位 +
            // sceneEdited（宿主置脏 + 防抖自动下发链）
            connect(clip, &AbstractClipModel::appearanceChanged, this,
                    [this, clip]() {
                        if (loading_) return;
                        if (Clip* c = locateWorkClip(clip->clipAnchor()))
                            c->note = clip->noteName().toStdString();
                        dirty_clips_.insert(
                            clip->clipAnchor().toStdString());
                        emit sceneEdited();
                    });
            td->clips.push_back(clip);
        }
    }

    // ---- 标记点表（2026-12-07）：ms::Timeline.markers → 模型容器 ----------
    // 装载灌值（setMarkers 不触发 onMarkersChanged 回写，无回环）；视图
    // 旗标经 markersChanged 信号重绘。
    {
        QList<BaseTimeLineModel::TimelineMarker> mks;
        mks.reserve(static_cast<int>(scene.timeline.markers.size()));
        for (const auto& m : scene.timeline.markers) {
            BaseTimeLineModel::TimelineMarker mk;
            mk.id     = QString::fromStdString(m.id);
            mk.name   = QString::fromStdString(m.name);
            mk.timeUs = m.time_us;
            mks.push_back(mk);
        }
        setMarkers(mks);
    }

    rebuildIndex();           // clip 指针 → (trackRow, clipRow) 索引（基类）
    onUpdateTimeLineLength(); // 聚合总长（max end）并广播 S_LengthChanged
    endResetModel();

    loading_ = false;
    dirty_clips_.clear();     // 刚从权威场景对齐，脏片段清单一并作废
    rebuildSendSnapshot();    // 时敏发送快照全量重建（2026-11-22 治本）
}

// ---------------------------------------------------------------------------
// 属性面板 → 模型：单 clip 几何（增量，不 reset、不重置视图缩放）
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::setClipGeometryFromScene(
        const std::string& clip_id, std::int64_t start_us, std::int64_t dur_us) {
    const QString note = QString::fromStdString(clip_id);
    for (TrackData* td : m_tracks) {
        for (AbstractClipModel* clip : td->clips) {
            if (clip->clipAnchor() != note) continue;
            loading_ = true; // 本路径的 setStart/setEnd 信号不回写（值已同源）
            clip->setStart(start_us);
            clip->setEnd(std::max(start_us + dur_us, start_us + 1)); // 不足 1μs 钳 1μs
            loading_ = false;
            // 面板值对本 clip 恢复权威：移出脏清单（若之前在时间轴拖过它，
            // 本次面板编辑意味着面板值更新，时间轴旧拖拽不再需要回写）
            dirty_clips_.erase(note.toStdString());
            return;
        }
    }
}

void QtTimelineModelAdapter::setClipAssetFromScene(
        const std::string& clip_id, const std::string& asset_id) {
    const QString note = QString::fromStdString(clip_id);
    for (TrackData* td : m_tracks) {
        for (AbstractClipModel* clip : td->clips) {
            if (clip->clipAnchor() != note) continue;
            // 纯镜像更新（无信号、无回写）；动态派生跨 DLL 安全（MSVC /MD
            // 按 type_info 字符串比较——见 SceneClipModel 跨模块 RTTI 注释）
            if (auto* sc = dynamic_cast<SceneClipModel*>(clip))
                sc->setAssetId(QString::fromStdString(asset_id));
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// 标记点落定（2026-12-07）：标尺书签增删/移位 → 工作副本全量覆盖 +
// sceneEdited（进下发/undo 链）。装载灌值路径（setMarkers）不进本钩子。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onMarkersChanged() {
    if (!work_) return;
    work_->timeline.markers.clear();
    work_->timeline.markers.reserve(static_cast<size_t>(markers().size()));
    for (const auto& mk : markers()) {
        ms::Marker m;
        m.id      = mk.id.toStdString();
        m.name    = mk.name.toStdString();
        m.time_us = mk.timeUs;
        work_->timeline.markers.push_back(std::move(m));
    }
    emit sceneEdited();
}

// ---------------------------------------------------------------------------
// 唯一片段 id 生成（onAddClip / onDropMediaFile 创建路径共用）：
// clip-N 线性探测，与工作副本全表查重（收敛原两份同构探测循环）。
// ---------------------------------------------------------------------------
std::string QtTimelineModelAdapter::nextClipId() const {
    int next = 1; // 起点任意，靠查重推进
    for (;;) {
        const std::string cand = "clip-" + std::to_string(next++);
        bool clash = false;
        for (const auto& t : work_->timeline.tracks)
            for (const auto& c : t.clips)
                if (c.id == cand) { clash = true; break; }
        if (!clash) return cand;
    }
}

// ---------------------------------------------------------------------------
// 唯一素材 id 生成（2026-11-18 收敛原三份同构探测循环）：prefix-N 线性
// 探测，与工作副本素材全表查重（自动建素材三路径共用，单点维护）。
// ---------------------------------------------------------------------------
std::string QtTimelineModelAdapter::uniqueAssetId(const char* prefix) const {
    int next = 1; // 起点任意，靠查重推进
    for (;;) {
        const std::string cand = std::string(prefix) + "-" + std::to_string(next++);
        bool clash = false;
        for (const auto& a : work_->assets)
            if (a.id == cand) { clash = true; break; }
        if (!clash) return cand;
    }
}

// ---------------------------------------------------------------------------
// 片段类型 → 媒体库分类（2026-11-12 用户定案：片段媒体文件选择统一走
// 媒体库 SelectorComboBox，本映射决定候选列表的分类；Live 无文件随 pb
// 分发，面板媒体区整体隐藏，映射值不参与运行）。
// ---------------------------------------------------------------------------
static MediaLibrary::Category categoryForKind(AssetKind kind);

// 【P2-B 元数据下放 2026-11-17】原 kindPageName 表（AssetKind → 专属页
// 页签中文名）删除——页签名归插件声明 ClipPlugInterface::clipDisplayName
//（该表曾漂移：Artnet/Mapping 缺失落兜底「属性」，11-17 实证；类型显示
// 知识留宿主即会再漂，与轨道去类型化同原则下放类型跟片段走）。


// ---------------------------------------------------------------------------
// 片段自定义面板工厂注入（片段创建路径统一入口）：
//   loadSceneToModel / onAddClip → configureClipPanel
// 组合面板打开时经 clipPropertyWidget() 调到注入的闭包，实时组装素材/变换
// 编辑区（见 makeClipPropertyPanel）。dynamic_cast 失败（插件 ABI 断裂/
// 基类骨架兜底）时打印警告——组合面板将没有自定义区，必须留痕排障。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::configureClipPanel(SceneClipModel* sc,
                                                const std::string& clip_id,
                                                const QString& type) {
    if (!sc) return;
    // 【2026-11-27 UAF 面修复】闭包存进长寿命 SceneClipModel——适配器先亡
    // 时被调即 UAF。统一 QPointer 守卫（与 572 行 aguard 同构）：适配器
    // 已亡 → 工厂返回 nullptr（面板退化为库通用区）/写回返回 false（模型
    // 下一拍 sync 重灌对齐）。
    QPointer<QtTimelineModelAdapter> aguard(this);
    // 工厂闭包捕获适配器守卫、片段 id（回写定位锚）与轨道类型（候选过滤）
    sc->setClipPanelFactory(
        [aguard, clip_id, type]() -> QWidget* {
            return aguard ? aguard->makeClipPropertyPanel(clip_id, type)
                          : nullptr;
        });
    // 关键帧写回闭包组：时间轴片段带编辑（合并菱形拖拽/右键删除）→ 模型
    // 镜像先行 → 各自闭包 → applyTweenKey*（us 落盘 + sceneEdited + 面板
    // 广播）。返回 false = 拒绝（片段已删/无键可动/适配器已亡），模型据此
    // 在下一拍 sync 重灌对齐；拖拽路径高频调用可忽略返回值。
    sc->setTweenKeyFrameMoveHandler(
        [aguard, clip_id](double old_frame, double new_frame) -> bool {
            return aguard &&
                   aguard->applyTweenKeyFrameMove(clip_id, old_frame, new_frame);
        });
    sc->setTweenKeyRemoveHandler(
        [aguard, clip_id](int channel, int key) -> bool {
            return aguard &&
                   aguard->applyTweenKeyRemove(clip_id, channel, key);
        });
    std::fprintf(stderr, "clip-panel: factory injected clip=%s type=%s\n",
                 clip_id.c_str(), type.toUtf8().constData());
    std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// 片段属性面板工厂（SceneClipModel::clipPropertyWidget → 此闭包）：
// 打开时刻实时组装——工作副本快照 + 当前绑定展示名（从工作副本素材表解析，
// 候选下拉已移除）+ 写回/导入钩子。宿主未注入 hooks_（如单测环境）时
// 返回 nullptr，组合面板只含库通用区（时间/颜色/备注），行为退化为原生默认。
// ---------------------------------------------------------------------------
QWidget* QtTimelineModelAdapter::makeClipPropertyPanel(
        const std::string& clip_id, const QString& type) {
    // 出口 1：宿主未注入 hooks（单测环境/时序异常）——退化为纯通用区
    if (!hooks_.import_media) {
        std::fprintf(stderr,
                     "clip-panel: %s: hooks not injected, no custom section\n",
                     clip_id.c_str());
        std::fflush(stderr);
        return nullptr;
    }
    // 出口 2：工作副本里找不到片段（已被删，防御）
    Clip* c = locateWorkClip(QString::fromStdString(clip_id));
    if (!c) {
        std::fprintf(stderr,
                     "clip-panel: %s: clip not found in working copy, no custom section\n",
                     clip_id.c_str());
        std::fflush(stderr);
        return nullptr;
    }
    const AssetKind kind = kindForType(type);
    // 【P2-B 元数据下放 2026-11-17】插件工厂查询前置：页 3 专属区工厂与
    // 类型显示元数据（clipDisplayName/hasMediaBinding/bindingHint）同源
    // ——类型显示知识归插件声明，宿主 if 链退役（新类型零宿主改动）。
    // factory 空 = 插件缺位（.plugin 被删/未装载）：页 3 不加（同现状），
    // 媒体区显隐保守回退为显示（基类默认语义）。
    ClipPlugInterface* factory = nullptr;
    if (BasePluginLoader* pl = getPluginLoader())
        factory = pl->getPluginByType(type);
    // 当前绑定展示名：从工作副本素材表解析（找不到 = 空 → 面板显示未绑定
    // 引导/仅 id）。Live 素材无文件（path 恒空）——显示实况源状态而非
    // 误导性的"未绑定"：未选源提示去实况区选择，已选源显示源名
    //（素材域动态知识，仍归宿主）。
    QString binding_name;
    if (kind == AssetKind::Live) {
        for (const auto& a : work_->assets)
            if (a.id == c->asset_id) {
                binding_name = a.live_source_name.empty()
                    ? tr("（实况源未选——在下方实况区选择）")
                    : QString::fromStdString(a.live_source_name);
                break;
            }
    } else if (kind == AssetKind::TestPattern) {
        // 测试图无文件（path 恒空）——显示图案名而非误导性的"未绑定"
        for (const auto& a : work_->assets)
            if (a.id == c->asset_id) {
                binding_name = a.pattern_name.empty()
                    ? tr("SMPTE 彩条（默认）")
                    : QString::fromStdString(a.pattern_name);
                break;
            }
    } else {
        for (const auto& a : work_->assets)
            if (a.id == c->asset_id) {
                binding_name =
                    QFileInfo(QString::fromStdString(a.path)).fileName();
                break;
            }
    }
    // 无媒体绑定语义类型：插件声明的说明文案覆盖（原宿主 AssetKind if 链
    // 硬编码文案——Control/Artnet/Mapping——下放插件 bindingHint；文案空
    // 的类型如 Text 保持宿主解析结果，与原行为一致）
    if (factory && !factory->hasMediaBinding()) {
        const QString hint = factory->bindingHint();
        if (!hint.isEmpty()) binding_name = hint;
    }
    // 【P3 装配收拢 2026-11-17】owner_model 注入：页 1 顶部自治装配库通用
    // 区（ClipTimePanel 时间属性 + ClipAppearancePanel 片段属性，OSC 外控
    // 登记随 ClipTimePanel 构造自治）——原 BaseClass initPropertyWidget 的
    // 通用区装配职责随面板迁库收拢进构造。
    auto* panel = new ClipPropertyPanel(*c, categoryForKind(kind), binding_name,
                                        findClipModelByAnchor(clip_id));
    // 【P2-B】媒体区显隐 = 插件声明（原 Live/Text/Control/Artnet/Mapping
    // 五类型 if 链退役——声明在各自插件 hasMediaBinding()）
    if (factory && !factory->hasMediaBinding())
        panel->setMediaSectionVisible(false);
    // 登记到广播注册表（双向同步）：此后画布拖拽/另一面板写回/时间轴拖动
    // 等一切工作副本变化经 refreshClipPanels 灌进本面板（非焦点控件）。
    // 面板销毁由 QPointer 自动感知，广播时惰性清理，无需关闭回调。
    panel_refs_[clip_id].push_back({panel, PanelRef::Kind::Generic});
    // 写回闭包：QPointer 双守护（组合面板/面板可能先于适配器销毁；
    // 2026-11-27 补适配器守卫——闭包存进面板，适配器先亡时被调即 UAF）。
    // 【前提 F7-e】回调恒在 UI 线程触发——QPointer 的悬垂判定依赖所属
    // 线程的 destroyed 信号，跨线程回调此守卫不成立。
    QPointer<ClipPropertyPanel> guard(panel);
    QPointer<QtTimelineModelAdapter> aguard(this);
    panel->setApplier([this, aguard, clip_id, guard]() {
        if (!aguard || !guard) return; // 面板/适配器已销毁（信号队列残留），忽略
        applyClipPanelMerge(clip_id, guard.data());
    });
    // 【2026-11-27 UAF 面修复】导入闭包原先裸捕获 this——闭包存进面板
    // std::function，适配器先亡时被调即 UAF；套 aguard 守卫（与 configure
    // ClipPanel 修法同构）。
    QPointer<QtTimelineModelAdapter> iguard(this);
    panel->setImporter([iguard, kind](const QString& file, std::string& err)
                           -> Asset {
        if (!iguard) { err = "timeline adapter destroyed"; return {}; }
        return iguard->hooks_.import_media(file, kind, err);
    });

    // ---- 变换与关键帧合并区（2026-11-06 方案 A，全类型片段追加）------------
    // 【2026-11-13 三页式改版】先追加 = 第 2 页「动画」（页序：通用 → 动画
    // → 专属）。X/Y/Z/宽/高/旋转/不透明度七属性唯一编辑区（2026-11-06 用户
    // 拍板：原画布变换区退役——值恒显示播放头处最终结果，通道启用=改值即
    // 打键 auto-key / 未启用=静态基准）。登记进 panel_refs_ 统一广播注册表
    //（Kind::Tween，P1-A1 三表合一）；
    // 写回经 applyClipTweenEdit（按 clip id 定位 → clip.tweens 无条件覆盖 +
    // transform 静态脏字段合并 + sceneEdited）；播放头注入使值框恒显示播放
    // 头处结果（WATCHOUT 语义）。
    {
        // 【P4-A 暴露面 schema 化 2026-11-17】动画页 = 插件声明
        //（tweenExposure）：page_visible=false 整页不加（Control/Artnet
        // 无 transform 语义）；exposed_keys 白名单过滤属性行（Audio=仅
        // audio_gain，行不生成）。factory 缺失 = 默认全暴露（保守兜底，
        // 与基类虚默认一致——不因插件加载失败而丢失动画能力）
        const ClipTweenExposure expo =
            factory ? factory->tweenExposure() : ClipTweenExposure{};
        // 【拆帧·页级 2026-11-20】装配帧实测 20ms（通用面板 8 + 动画区
        // 12）——通用页本帧装配先行，动画页下一帧追加（singleShot）：
        // 任何一帧阻塞 <15ms，预览画布 33ms 节拍不再被推迟。防御：QPointer
        // 双守卫 + locateWorkClip 现取（片段可能在帧间被删）。
        if (expo.page_visible) {
            QPointer<ClipPropertyPanel> panel_guard(panel);
            QPointer<QtTimelineModelAdapter> aguard(this);
            QTimer::singleShot(0, this, [this, aguard, panel_guard,
                                         clip_id, expo]() {
                if (!aguard || !panel_guard) return; // 适配器/面板已销毁
                Clip* cc =
                    locateWorkClip(QString::fromStdString(clip_id));
                if (!cc) return; // 帧间被删（防御）
                auto* tsec = new TweenSection(*cc, expo, panel_guard.data());
                panel_guard->appendSection(tsec, tr("效果"));
                panel_refs_[clip_id].push_back({tsec, PanelRef::Kind::Tween});
                QPointer<TweenSection> wguard(tsec);
                // 【守卫补齐 2026-11-20】回调捕适配器 QPointer——适配器先亡
                // 时回调短路（getPlayheadPos/applyClipTweenEdit 都是适配器
                // 方法，裸 this 捕获是 UAF 面；与 wguard 双守卫同构）。
                tsec->setPlayheadFn([this, aguard]() {
                    return aguard ? getPlayheadPos() : qint64{0};
                });
                // 尺寸行 ⟲ 默认值（2026-11-09 补设）：绑定素材的原始像素
                // 宽高（无绑定素材/宽高 0 如 Live 不注入——⟲ 点击不动作）
                if (const Asset* sa = work_ ? work_->findAsset(cc->asset_id)
                                            : nullptr;
                    sa && sa->width > 0 && sa->height > 0)
                    tsec->setSizeDefaultHint(sa->width, sa->height);
                tsec->setApplier([this, aguard, clip_id, wguard]() {
                    if (!wguard || !aguard) return; // 区块/适配器已销毁
                    applyClipTweenEdit(clip_id, wguard.data());
                });
                // 播放头钩子/写回钩子就位后重灌一次：打开即显示当前播放头
                // 处的插值值（构造时钩子未注入，数值是静态基准兜底）
                tsec->refreshFrom(*cc);
            });
        }
    }

    // ---- 片段专属编辑区（2026-11-13 片段插件化）= 第 3 页 ------------------
    // 宿主不持有任何具体 Section 类型——按片段类型从插件表取工厂，经
    // ClipPlugInterface::createPropertySection 扩展点加载（文本区随
    // text.plugin、实况区随 live.plugin）；未绑定对应素材/插件未供给时
    // 返回 nullptr——页不加（用户定案「没有的话就不嵌入」）。区块实现
    // ClipSectionInterface 的登记 panel_refs_ 统一广播注册表（Kind::Section，
    // P1-A1 三表合一）；字段写回已
    // 内化进区块（直接写绑定素材），编辑落定经 ctx.on_edited 回调
    //（sceneEdited + 广播）。页签 = 插件声明 clipDisplayName（P2-B 下放）。
    if (factory) {
        ms::ClipSectionContext ctx;
        ctx.clip  = c;
        ctx.scene = work_;
        // 编辑落定闭包：QPointer 守护适配器（面板/区块可能先于适配器销毁）
        // 【P1-A2 收编】三腿编排收口进 notifyClipEdited（镜像回推 +
        // sceneEdited + 广播），与通用/Tween 写回路径同构。
        QPointer<QtTimelineModelAdapter> aguard(this);
        ctx.on_edited = [this, aguard, clip_id]() {
            if (!aguard) return;
            // 【2026-11-15 片段移植】业务 JSON → 模型镜像回推：区块写
            // 完工作副本 clip_data 后，把最新值灌给模型（setClipPayload
            // ——Artnet 播放读镜像；幂等 diff 在模型侧）。模型 setEnd
            // 自适应触发的 lengthChanged → onClipGeometryChanged 会把
            // 自适应时长写回工作副本（链路闭环）。
            notifyClipEdited(clip_id, /*mirror_payload=*/true);
        };
        // 【2026-11-15 悬垂修复】片段实时定位回调：tr.clips 是
        // vector<Clip>，片段增删会搬移元素——工厂时刻的 ctx.clip 在
        // 结构变化后失效。Section 写回/读取统一走本回调现取当前对象
        //（Control 片段"改 0 跳回 1"：写悬垂丢失 + 灌新位置旧值实证）。
        ctx.clip_lookup = [aguard, clip_id]() -> Clip* {
            return aguard
                ? aguard->locateWorkClip(QString::fromStdString(clip_id))
                : nullptr;
        };
        // 【标记点 2026-12-07】marker 表现查（Jump 面板下拉数据源）：
        // 经适配器访问器现取工作副本（work_ 指针装载期可能被替换，
        // 捕获者不得缓存旧指针）；值拷贝过界（跨 DLL 纯 C++ 结构体）。
        ctx.marker_lookup = [aguard]() -> std::vector<ms::Marker> {
            if (!aguard || !aguard->workScene()) return {};
            return aguard->workScene()->timeline.markers;
        };
        if (QWidget* sec = factory->createPropertySection(&ctx, panel)) {
            // 页签 = 插件声明 clipDisplayName（P2-B 下放；未声明类型 =
            // clipType() 英文兜底，一眼可见漏声明）
            panel->appendSection(sec, factory->clipDisplayName());
            panel_refs_[clip_id].push_back({sec, PanelRef::Kind::Section});
        }
    }
    return panel;
}

// ---------------------------------------------------------------------------
// 编辑落定统一编排（P1-A2 收编 2026-11-17）：所有"工作副本片段字段被
// 编辑"路径的公共尾部。
//   * mirror_payload（按需）：工作副本 clip_data → 模型镜像回推
//    （setClipPayload——插件专属区编辑路径专用；Artnet 播放读镜像，
//     幂等 diff 在模型侧。模型 setEnd 自适应触发的 lengthChanged →
//     onClipGeometryChanged 会把自适应时长写回工作副本，链路闭环）；
//   * sceneEdited："未下发"提示 + 自动下发链路（EditorWindow 挂接）；
//   * refreshClipPanels：广播灌值（各区块 QSignalBlocker 防回环 +
//     焦点保护自治，广播 → 灌显示 → 不写回）。
// 【不对称修复】原 applyClipPanelMerge 尾缺广播腿（靠间接链兜底），
// 本函数使四条写回路径（通用合并 / Tween 区 / 专属区 on_edited /
// 时间轴键编辑）机制性同腿。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::notifyClipEdited(const std::string& clip_id,
                                              bool mirror_payload) {
    if (mirror_payload) {
        if (Clip* cc = locateWorkClip(QString::fromStdString(clip_id)))
            if (AbstractClipModel* m = findClipModelByAnchor(clip_id))
                m->setClipPayload(QString::fromStdString(cc->clip_data));
    }
    emit sceneEdited();
    refreshClipPanels(clip_id);
    rebuildSendSnapshot(); // 编辑漏斗统一挂点（2026-11-22 治本）——面板/
                           // 专属区/键编辑四条写回路径全过此处，快照随
                           // 编辑落定换血（worker ≤5ms 采纳）
    // 撤销收编（属性面板/Tween 键/插件专属区统一漏斗——一处覆盖全部
    // 面板类编辑；滑杆连发经合并窗口折叠为一条）
    undoCheckpoint("修改属性");
}

// ---------------------------------------------------------------------------
// 面板写回（合并语义）：工作副本当前值（含通用面板/拖拽/画布的最新修改）
// + 面板 dirty 字段（applyTo 只覆盖置位字段）→ 写回 + 模型镜像 + sceneEdited
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::applyClipPanelMerge(
        const std::string& clip_id, ClipPropertyPanel* panel) {
    if (!work_ || !panel) return;
    Clip* c = locateWorkClip(QString::fromStdString(clip_id));
    if (!c) return; // 片段已被删：面板后续编辑静默忽略（库面板同样语义）

    const std::string old_asset = c->asset_id;
    Clip merged = *c;        // 工作副本当前值打底
    panel->applyTo(merged);  // 只覆盖面板脏字段（防过期快照交叉覆盖）
    *c = merged;

    // 总时长兜底：片段出点超过总时长时拉长（TimelineEngine 求值边界）
    const us end = c->start_us + c->duration_us;
    if (end > work_->timeline.duration_us)
        work_->timeline.duration_us = end;

    // 模型镜像：素材变化 → assetId（画布渲染/依赖联动用）
    if (c->asset_id != old_asset) {
        setClipAssetFromScene(clip_id, c->asset_id);
        // 【宽高联动 2026-11-04 用户反馈"添加媒体后宽高一直为 0"；2026-11-06
        // 方案 A 随画布变换区自 ClipPropertyPanel 迁入】视频/图片素材（有
        // 像素尺寸）在当前宽/高未设（<=0，新片段默认态）时自动回填素材
        // 原始宽高——合并区所见即生效值。仅在未设尺寸时回填：用户已手工
        // 设定的宽高不被换绑覆盖；音频/文本素材无像素尺寸不联动。
        //（渲染/依赖两侧本就有 w<=0 auto-size 同源语义，此处回填只为
        //  UI 可辨识 + 用户可下手改；数据语义不变。）
        const Asset* na = work_->findAsset(c->asset_id);
        if (na && na->width > 0 && na->height > 0 &&
            (c->transform.w <= 0.0 || c->transform.h <= 0.0)) {
            c->transform.w = static_cast<double>(na->width);
            c->transform.h = static_cast<double>(na->height);
        }
    }
    // 时长若被面板改动（素材联动），时间轴片段长度跟随（loading_ 屏蔽回写）
    setClipGeometryFromScene(clip_id, c->start_us, c->duration_us);

    // 【P1-A2】落定编排收口：sceneEdited + 广播（原只 emit 不广播——
    // 靠 refreshSceneViews 间接链兜底的不对称在此补齐）
    notifyClipEdited(clip_id);
}

// ---------------------------------------------------------------------------
// 【2026-11-13 片段插件化】原 applyClipTextEdit/applyClipLiveEdit 已随专属
// 区块内化（Text/Live 区块直写绑定素材 + ctx.on_edited 落定回调）——字段
// 级写回归片段插件，宿主只保留 sceneEdited 编排与面板广播。
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Tween 区写回（2026-11-05 Tween 体系）：TweenSection 控件态 → 工作副本
// clip.tweens（tween 域唯一写者，无条件覆盖——通道增删/关键帧编辑全部在
// 区块内存态发生，这里只做拷贝落盘）→ sceneEdited（"未下发"提示 + 自动
// 下发链路）。尾部 refreshClipPanels 广播灌值：Tween 区 refreshFrom 带
// QSignalBlocker 防回环（广播 → 灌显示 → 不写回）；通用区/文本区灌回的
// 是刚写回的同值，无视觉扰动。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::applyClipTweenEdit(const std::string& clip_id,
                                                TweenSection* section) {
    if (!work_ || !section) return;
    Clip* c = locateWorkClip(QString::fromStdString(clip_id));
    if (!c) return; // 片段已被删：后续编辑静默忽略（其他区块同语义）

    section->applyTo(*c); // 控件态 → clip.tweens（tween 域唯一写者）

    // 【诊断 MS_KEY_DBG=<文件路径>】抠像参数写回落点（2026-12-06 预览
    // 不生效排查）——每条开合追加写，不依赖进程 stderr 管道存活）
    if (const char* dbg = std::getenv("MS_KEY_DBG")) {
        if (FILE* f = fopen(dbg, "a")) {
            std::fprintf(f,
                         "apply clip=%.8s mode=%d color=(%.2f,%.2f,%.2f)"
                         " min=%.2f max=%.2f spill=%d mask=%d inv=%d\n",
                         clip_id.c_str(), c->transform.key_mode,
                         c->transform.key_color[0], c->transform.key_color[1],
                         c->transform.key_color[2], c->transform.key_min,
                         c->transform.key_max, c->transform.key_spill ? 1 : 0,
                         c->transform.key_view_mask ? 1 : 0,
                         c->transform.key_invert ? 1 : 0);
            fclose(f);
        }
    }

    // 模型镜像同步：通道增删/关键帧增删改后，时间轴菱形随之重绘
    //（appearanceChanged → dataChanged → updateClipGeometry 局部刷新）
    syncClipTweenDots(clip_id);

    notifyClipEdited(clip_id); // 【P1-A2】sceneEdited + 广播统一收口
}

// ---------------------------------------------------------------------------
// 【Tween 时间轴镜像】工作副本 clip.tweens → 该片段模型关键帧镜像重灌
//（面板"记录/删除/插值编辑"后菱形跟随；拖拽路径不经此——镜像先动、
// 工作副本随后落值，重灌反而会打断拖拽中的小数帧）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::syncClipTweenDots(const std::string& clip_id) {
    if (!work_) return;
    Clip* c = locateWorkClip(QString::fromStdString(clip_id));
    if (!c) return; // 片段已删：无镜像可灌
    const QString note = QString::fromStdString(clip_id);
    for (TrackData* td : m_tracks) {
        if (!td) continue;
        for (AbstractClipModel* clip : td->clips) {
            if (clip->clipAnchor() != note) continue;
            if (auto* sc = dynamic_cast<SceneClipModel*>(clip))
                sc->setTweenChannels(buildTweenDots(*c, work_->canvas_w,
                                                    work_->canvas_h));
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// 【画布 auto-key 镜像（#89）】全量重灌：画布拖拽/方向键 auto-key 直写
// 工作副本（tweenAutoKeyWrite），不经 applyClipTweenEdit——此处补镜像，
// 片段带菱形随之出现（appearanceChanged → dataChanged → 局部重绘）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::syncAllClipTweenDots() {
    if (!work_) return;
    for (TrackData* td : m_tracks) {
        if (!td) continue;
        for (AbstractClipModel* clip : td->clips) {
            auto* sc = dynamic_cast<SceneClipModel*>(clip);
            if (!sc) continue;
            const Clip* c = locateWorkClip(sc->clipAnchor());
            if (!c) continue; // 片段已删：模型对象应随重建消失，防御跳过
            sc->setTweenChannels(buildTweenDots(*c, work_->canvas_w,
                                                work_->canvas_h));
        }
    }
}

// ---------------------------------------------------------------------------
// 时间轴关键帧编辑写回（模型镜像帧域 → 工作副本 clip.tweens us 域）。
// 2026-11-09 合并关键帧模式：拖拽走 applyTweenKeyFrameMove（全通道桶移动，
// 通道内升序由模型桶级邻钳保证）；另有单通道删键 applyTweenKeyRemove
//（右键"按参数删除"）。（原单键底层入口 applyTweenKeyMove 已删除：
// 收编后无任何消费者，死代码清理。）
// ---------------------------------------------------------------------------

/// 右键菜单删键（模型镜像在确认后才删）。空通道连通道一起删（R8 非空
/// 纪律：空通道不可序列化；镜像侧同步删通道，通道序保持一致）。
bool QtTimelineModelAdapter::applyTweenKeyRemove(const std::string& clip_id,
                                                 int channel, int key) {
    if (!work_) return false;
    Clip* c = locateWorkClip(QString::fromStdString(clip_id));
    if (!c) return false;
    if (channel < 0 || channel >= (int)c->tweens.size()) return false;
    auto& keys = c->tweens[channel].keys;
    if (key < 0 || key >= (int)keys.size()) return false;

    keys.erase(keys.begin() + key);
    if (keys.empty())
        c->tweens.erase(c->tweens.begin() + channel);
    notifyClipEdited(clip_id); // 【P1-A2】sceneEdited + 广播统一收口
    return true;
}

/// 合并菱形拖拽移动（2026-11-09 Resolve 模式）：把时刻 old_us 处全部
/// 通道的键统一移到 new_us。通道内升序不变量由模型桶级邻钳保证（桶序
/// 保持 = 各通道键序保持），此处只做 μs 取整 + 片段区间钳制。值不动（值
/// 编辑唯一入口 = 属性面板 auto-key）。返回是否有键被移动。
bool QtTimelineModelAdapter::applyTweenKeyFrameMove(const std::string& clip_id,
                                                    double old_us,
                                                    double new_us) {
    if (!work_) return false;
    Clip* c = locateWorkClip(QString::fromStdString(clip_id));
    if (!c) return false; // 片段已删（其他编辑路径同语义）

    // μs 取整（镜像桶化同口径）
    const std::int64_t old_t = (std::int64_t)std::llround(old_us);
    std::int64_t new_t = (std::int64_t)std::llround(new_us);
    // 片段区间钳制（关键帧本地时间 ∈ [0, duration_us]，R8 校验不变量）
    new_t = std::clamp<std::int64_t>(new_t, 0,
                                     std::max<std::int64_t>(0, c->duration_us));
    if (new_t == old_t) return false; // 量化后无位移（拖拽静止防抖）

    bool any = false;
    for (auto& tw : c->tweens)
        for (auto& k : tw.keys)
            if (k.t_us == old_t) { k.t_us = new_t; any = true; }
    if (!any) return false; // 该时刻无键（镜像/副本短暂漂移防御）
    notifyClipEdited(clip_id); // 【P1-A2】sceneEdited + 广播统一收口
    return true;
}

// ---------------------------------------------------------------------------
// 【Tween 专用·播放头驱动刷新】播放头移动 → 已打开 Tween 区的"播放头处
// 数值显示"重灌。遍历统一注册表 panel_refs_ 过滤 Tween 类（注册表空 =
// 零开销，播放期每帧 echo seekTo 驱动下高频调用安全）；每区块独立定位
// 片段（删除/重载后 locateWorkClip 落空即跳过，QPointer 失效项跳过——
// 惰性清理交给 refreshClipPanels 的常规路径）。只动显示：refreshFrom 内
// QSignalBlocker 防回环，不产生写回/sceneEdited。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::refreshTweenPanelsPlayhead() {
    if (panel_refs_.empty() || !work_) return; // 常态零开销
    for (auto& kv : panel_refs_) {
        bool has_tween = false;
        for (const PanelRef& e : kv.second)
            if (e.kind == PanelRef::Kind::Tween && !e.w.isNull())
                has_tween = true;
        if (!has_tween) continue;
        // 惰性清理已销毁区块（随宿主面板关闭销毁；死项任意 Kind 一并清）
        kv.second.erase(std::remove_if(kv.second.begin(), kv.second.end(),
                                       [](const PanelRef& e) {
                                           return e.w.isNull();
                                       }),
                        kv.second.end());
        Clip* c = locateWorkClip(QString::fromStdString(kv.first));
        if (!c) continue; // 片段已删：显示冻结在最后状态（同既有语义）
        for (const PanelRef& e : kv.second) {
            if (e.kind != PanelRef::Kind::Tween) continue;
            if (auto* s = qobject_cast<TweenSection*>(e.w.data()))
                s->refreshFrom(*c);
        }
    }
}

// ---------------------------------------------------------------------------
// 【Curve 专用·播放头驱动刷新（2026-12-07 曲线片段移植）】播放头移动 →
// 已打开 Curve 专属区的实时播放位置回显（CurveViewport 播放弧段/位置点 +
// 输出 readout——节点体系 publishAt 的显示半边；发送半边在 SendScheduler
// 快照线程，与此无涉）。
// 插件边界零 include（主程序源不含插件目录源码铁律）：Section 区块按
// metaObject 现查 refreshPlayhead(long long) 槽——CurveClipSection 自声明
// 该槽，无此槽的 section（Text/Live/Control…）indexOfMethod<0 直接跳过
//（鸭子分派，每 40ms×面板数的字符串查找成本可忽略）。QMetaMethod::invoke
// 直连同栈（本函数只在 GUI 线程被调）。注册表空时零开销。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::refreshCurvePanelsPlayhead(
        std::int64_t now_us) {
    // 【审计 CONC-3】下方 invoke 用 Qt::DirectConnection 直连同栈——
    // 本函数只在 GUI 线程被调（播放 tick/拖播放头），断言守住该前提
    //（debug 生效，release 零成本）。
    Q_ASSERT(QThread::currentThread() == thread());
    if (panel_refs_.empty() || now_us < 0) return; // 常态零开销
    for (auto& kv : panel_refs_) {
        for (const PanelRef& e : kv.second) {
            if (e.kind != PanelRef::Kind::Section || e.w.isNull()) continue;
            // 不可见区块（面板关闭/隐藏/折叠）不 invoke——QOpenGLWidget
            // 隐藏态 update 无意义，省掉 invoke 与 metaObject 查找
            if (!e.w.data()->isVisible()) continue;
            const QMetaObject* mo = e.w.data()->metaObject();
            const int idx =
                mo->indexOfMethod("refreshPlayhead(long long)");
            if (idx < 0) continue; // 非 Curve 区块（无此槽）
            mo->method(idx).invoke(e.w.data(), Qt::DirectConnection,
                                   Q_ARG(qint64, now_us));
        }
    }
}

// ---------------------------------------------------------------------------
// 【双向同步·模型→面板向】广播刷新：工作副本当前值 → 该片段所有打开中
// 属性面板的非焦点控件（灌值不产生编辑事件，refreshFrom 内 QSignalBlocker
// 防回环——广播链路：本函数 → refreshFrom，不会重新触发 sceneEdited）。
// 触发源（EditorWindow 挂接）：refreshSceneViews 汇聚点（时间轴拖动/面板
// 写回/装载等一切内容变化）+ 画布 sceneEdited（画布拖拽/方向键）。
// 【P1-A1 收编】三张注册表合一后 = 单表惰性清理 + Kind 分派一次遍历；
// 各 Kind 灌值语义逐条不变：
//   Generic → ClipPropertyPanel::refreshFrom（Clip 域 + 绑定展示名）；
//   Tween   → TweenSection::refreshFrom（Clip 域 tweens，全类型片段）；
//   Section → ClipSectionInterface::refreshFromClip（实现侧按 clip->
//             asset_id 现查绑定素材 + 焦点保护/防回环自治）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::refreshClipPanels(const std::string& clip_id) {
    if (!work_) return;
    auto it = panel_refs_.find(clip_id);
    if (it == panel_refs_.end())
        return; // 该片段无打开面板（常态：零开销）
    auto& vec = it->second;
    // 惰性清理已销毁面板（组合面板关闭 / 对话框 WA_DeleteOnClose）
    vec.erase(std::remove_if(vec.begin(), vec.end(),
                             [](const PanelRef& e) { return e.w.isNull(); }),
              vec.end());
    if (vec.empty()) { // 区块全关：表项摘除（注册表随 UI 收缩）
        panel_refs_.erase(it);
        return;
    }

    // 工作副本已无此片段（时间轴删除/场景重载）：旧面板停止刷新——显示
    // 冻结在最后状态，由用户关闭（与"面板编辑已删片段被静默忽略"同语义）
    Clip* c = locateWorkClip(QString::fromStdString(clip_id));
    if (!c) return;

    // 绑定展示名：从工作副本素材表解析一次（与工厂同逻辑；空 = 未绑定）
    QString binding_name;
    for (const auto& a : work_->assets)
        if (a.id == c->asset_id) {
            binding_name =
                QFileInfo(QString::fromStdString(a.path)).fileName();
            break;
        }

    for (const PanelRef& e : vec) {
        switch (e.kind) {
        case PanelRef::Kind::Generic:
            if (auto* p = qobject_cast<ClipPropertyPanel*>(e.w.data()))
                p->refreshFrom(*c, binding_name);
            break;
        case PanelRef::Kind::Tween:
            if (auto* s = qobject_cast<TweenSection*>(e.w.data()))
                s->refreshFrom(*c);
            break;
        case PanelRef::Kind::Section:
            if (auto* ifc = qobject_cast<ClipSectionInterface*>(e.w.data()))
                ifc->refreshFromClip(c); // 实现侧现查素材/焦点保护自治
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// 全部打开中面板广播（undo/redo 恢复后的灌值收口，2026-11-26）：快照重灌
// 后对象值整体变化，逐 clip 按 panel_refs_ 现存键展开调 refreshClipPanels。
// 键快照先行——refreshClipPanels 内部惰性清理会摘表项，边迭代边调易踩
// unordered_map 失效。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::refreshAllOpenPanels() {
    std::vector<std::string> ids;
    ids.reserve(panel_refs_.size());
    for (const auto& kv : panel_refs_) ids.push_back(kv.first);
    for (const auto& id : ids) refreshClipPanels(id);
}

// ---------------------------------------------------------------------------
// 模型索引 → 工作副本下标（2026-11-15 选中分工：时间轴选中的 clip 高亮到
// 画布空间域用）。按 clipAnchor（ms clip id）匹配，返回 work 轨/片段下标，
// 供 MainWindow 直接 msCanvas_->highlight(4, tr, cl)。失败返回 false。
// ---------------------------------------------------------------------------
bool QtTimelineModelAdapter::workClipIndices(const QModelIndex& clip_index,
                                             int* track_idx,
                                             int* clip_idx) const {
    if (!work_ || !clip_index.isValid() || !clip_index.parent().isValid())
        return false;
    const int trackRow = clip_index.parent().row();
    if (trackRow < 0 || trackRow >= (int)m_tracks.size()) return false;
    TrackData* td = m_tracks[trackRow];
    if (!td || clip_index.row() < 0 ||
        clip_index.row() >= (int)td->clips.size())
        return false;
    AbstractClipModel* clip = td->clips[clip_index.row()];
    if (!clip) return false;
    const std::string id = clip->clipAnchor().toStdString();
    if (trackRow >= (int)work_->timeline.tracks.size()) return false;
    const auto& wclips = work_->timeline.tracks[trackRow].clips;
    for (int i = 0; i < (int)wclips.size(); ++i) {
        if (wclips[i].id != id) continue;
        if (track_idx) *track_idx = trackRow;
        if (clip_idx)  *clip_idx  = i;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// 回写定位：clipAnchor（ms clip id）→ 工作副本 Clip*
// 【2026-11-15 性能】拖拽/裁边会话中 onClipGeometryChanged 以 mouse-move
// 频率触发，全轨×全片段线性扫描（std::string 逐个比对）成为每帧开销。
// 加"上次命中下标"O(1) 快路径：clip id 全局唯一 → 下标处 id 比对成功即
// 命中；增删/换轨/vector 搬移使下标处 id 失配 → 回退全扫并更新（缓存只存
// 下标不存指针，搬移安全；语义与全扫完全一致）。
// ---------------------------------------------------------------------------
Clip* QtTimelineModelAdapter::locateWorkClip(const QString& note) {
    if (!work_) return nullptr;
    const std::string id = note.toStdString();
    auto& tracks = work_->timeline.tracks;
    if (m_lastLocateTrack >= 0 && m_lastLocateTrack < (int)tracks.size()) {
        auto& clips = tracks[m_lastLocateTrack].clips;
        if (m_lastLocateClip >= 0 && m_lastLocateClip < (int)clips.size() &&
            clips[m_lastLocateClip].id == id)
            return &clips[m_lastLocateClip];
    }
    for (int tr = 0; tr < (int)tracks.size(); ++tr) {
        auto& clips = tracks[tr].clips;
        for (int ci = 0; ci < (int)clips.size(); ++ci) {
            if (clips[ci].id != id) continue;
            m_lastLocateTrack = tr; // 命中：更新快路径锚（非 const 路径）
            m_lastLocateClip  = ci;
            return &clips[ci];
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// 模型定位：clipAnchor（ms clip id）→ 时间轴片段模型（2026-11-15 片段移植）
// 面板编辑落定后把工作副本 clip_data 回推给模型（setClipPayload）用；
// 全轨线性扫（面板编辑低频，O(n) 可接受）。
// ---------------------------------------------------------------------------
AbstractClipModel* QtTimelineModelAdapter::findClipModelByAnchor(
        const std::string& clip_id) {
    const QString anchor = QString::fromStdString(clip_id);
    for (TrackData* td : m_tracks) {
        if (!td) continue;
        for (AbstractClipModel* clip : td->clips)
            if (clip && clip->clipAnchor() == anchor) return clip;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// clip 几何变化 → 工作副本回写（实时路径）
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onClipGeometryChanged(AbstractClipModel* clip) {
    if (loading_ || !work_ || !clip) return;

    Clip* c = locateWorkClip(clip->clipAnchor());
    if (!c) return; // 模型里的片段不在工作副本（理论不可达；防御）

    c->start_us    = clip->start();
    c->duration_us = clip->length(); // length = end - start（μs 同基直传）
    // 总时长兜底：片段出点超过总时长时拉长（TimelineEngine 求值边界）
    const us end = c->start_us + c->duration_us;
    if (end > work_->timeline.duration_us)
        work_->timeline.duration_us = end;

    dirty_clips_.insert(clip->clipAnchor().toStdString()); // 按片段记脏
    emit sceneEdited();
    rebuildSendSnapshot(); // 几何回写 → 发送快照换血（拖拽中高频；快照
                           // 纯值构建微秒级，worker 单槽合并采纳）
    // 撤销收编（时间轴拖拽/改长的每拍落点）：拖拽全程经合并窗口吸收为
    // 一条（SceneHistory::kMergeMs）；before 取历史基线（写后调用约定）
    undoCheckpoint("移动片段");
}

// ---------------------------------------------------------------------------
// 撤销收编（离散一步式，2026-11-26 撤销机制）：装载中 / 复合操作抑制期 /
// 恢复抑制期（setActive(false)）→ 静默跳过。写后调用约定见
// SceneHistory::checkpoint（before 取上一条历史之后的场景——栈顶
// after ≡ 当前场景不变量）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::undoCheckpoint(const char* label) {
    if (!work_ || loading_ || undo_suppress_ > 0) return;
    hist_.checkpoint(label, *work_);
}

// ---------------------------------------------------------------------------
// 时间轴拖拽真会话（2026-11-26）：基类会话钩子（view beginClipDrag/
// finishClipDrag 调用）虚分派到此接管撤销历史——此前拖拽每拍落点
// （onClipGeometryChanged → undoCheckpoint"移动片段"）只靠 400ms 合并
// 窗口吸收，超窗即裂成多条历史（拖 2 秒 ≈ 4~5 条，Ctrl+Z 碎步回退）。
// 会话化后：begin 冻结 before 基线（此刻几何未变）+ 置位抑制；end 时
// *work_ 已被拖拽全程回写为终值（含跨轨/磁吸），一条历史收口。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::beginInteractiveGeometryChange(
        AbstractClipModel* clip, const QString& undoLabel) {
    BaseTimeLineModel::beginInteractiveGeometryChange(clip, undoLabel);
    if (!work_ || loading_ || !hist_.active()) return; // 不布防（end 对称跳过）
    ++undo_suppress_;          // 拖拽中每拍 checkpoint 静默（会话代管收编）
    geo_session_armed_ = true; // 对称撤防标记
    hist_.beginEdit(undoLabel.toStdString(), *work_); // 冻结 before 基线
}

void QtTimelineModelAdapter::endInteractiveGeometryChange() {
    // 基类收口：defer 解除 → 末拍 dataChanged 触发的 geometryChanged 链
    // 仍在抑制期（undo_suppress_ 未撤）→ 静默，不产生碎条历史。
    BaseTimeLineModel::endInteractiveGeometryChange();
    if (!geo_session_armed_) return;
    geo_session_armed_ = false;
    --undo_suppress_;          // 恢复离散收编
    hist_.endEdit(*work_);     // 一条历史收口（无位移 → before==after 丢弃）
}

// ---------------------------------------------------------------------------
// 撤销/重做执行（2026-11-26 撤销机制，焦点作用域入口落点）：取快照 →
// loadSceneToModel 全量重灌（唯一恢复通道，undoRestoring_ 绕过 setBase）→
// 菱形镜像重灌 + 面板广播 + display 防抖追平。恢复期间 setActive(false)
// 抑制收编（重灌触发的回写不入栈）。画布侧快捷键（WidgetShortcut）调用；
// \return true = 已恢复，宿主控件再做自身收尾（清选中/重绘/预览失效）。
// ---------------------------------------------------------------------------
bool QtTimelineModelAdapter::sceneUndo() {
    if (!work_ || hist_.inEdit() || !hist_.active()) return false;
    const auto snap = hist_.takeUndo(*work_);
    if (!snap) return false;
    hist_.setActive(false);
    undoRestoring_ = true;
    loadSceneToModel(*snap);   // 全量重灌（含 *work_ 对齐 + 模型重建 + 发送快照）
    undoRestoring_ = false;
    syncAllClipTweenDots();    // 菱形镜像重灌
    refreshAllOpenPanels();    // 打开中属性面板灌值
    requestAutoPublish();      // display 防抖追平（编辑同链）
    hist_.setActive(true);
    qDebug().noquote() << QStringLiteral("ms-adapter: undo -> %1")
                              .arg(QString::fromStdString(hist_.redoLabel()));
    emit sceneRestored(); // 画布收尾（高亮/预览/重绘，setTimelineAdapter 内接线）
    return true;
}

bool QtTimelineModelAdapter::sceneRedo() {
    if (!work_ || hist_.inEdit() || !hist_.active()) return false;
    const auto snap = hist_.takeRedo(*work_);
    if (!snap) return false;
    hist_.setActive(false);
    undoRestoring_ = true;
    loadSceneToModel(*snap);
    undoRestoring_ = false;
    syncAllClipTweenDots();
    refreshAllOpenPanels();
    requestAutoPublish();
    hist_.setActive(true);
    qDebug().noquote() << QStringLiteral("ms-adapter: redo -> %1")
                              .arg(QString::fromStdString(hist_.undoLabel()));
    emit sceneRestored(); // 画布收尾（高亮/预览/重绘，setTimelineAdapter 内接线）
    return true;
}

// ---------------------------------------------------------------------------
// 兜底同步：模型 → 工作副本（下发补丁前调用）
// ---------------------------------------------------------------------------
// 注意：只回写 dirty_clips_ 中的片段——面板写入的精确 us 值（帧界之间）
// 不能被模型的帧量化值覆盖，全量同步会静默篡改用户编辑。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::syncModelToWorkScene() {
    if (!work_ || dirty_clips_.empty()) return;
    for (TrackData* td : m_tracks) {
        if (!td) continue;
        for (AbstractClipModel* clip : td->clips) {
            const std::string id = clip->clipAnchor().toStdString();
            if (!dirty_clips_.count(id)) continue; // 未在时间轴改过，跳过
            Clip* c = locateWorkClip(clip->clipAnchor());
            if (!c) { dirty_clips_.erase(id); continue; } // 已被删（防御）
            c->start_us    = clip->start();
            c->duration_us = clip->length(); // μs 同基直传
            const us end = c->start_us + c->duration_us;
            if (end > work_->timeline.duration_us)
                work_->timeline.duration_us = end;
        }
    }
    dirty_clips_.clear(); // 已同步
}

// ---------------------------------------------------------------------------
// 轨道行数据写（2026-11-25 mute/solo）：基类写 TrackData UI 镜像 + dataChanged
// → 此处补写 work_（ms::Track 权威事实，随场景 pb 分发）+ sceneEdited。
// 「模型轨 row = work_ 轨 row」不变量定位轨道（onMoveTrack/onDeleteTrack
// 双侧同步维护）；越界防御跳过（双表失步信号，与 onAddClip 同款防御）。
// ---------------------------------------------------------------------------
bool QtTimelineModelAdapter::setData(const QModelIndex& index,
                                     const QVariant& value, int role) {
    const bool ok = BaseTimeLineModel::setData(index, value, role);
    if (!ok || loading_ || !work_) return ok;
    if (role != TimelineRoles::TrackMuteRole &&
        role != TimelineRoles::TrackSoloRole)
        return ok; // 其余 role：基类已处理，无业务补写
    if (index.parent().isValid() ||
        index.row() < 0 ||
        index.row() >= (int)work_->timeline.tracks.size())
        return ok; // 非轨道行/越界：防御跳过
    ms::Track& tr = work_->timeline.tracks[index.row()];
    if (role == TimelineRoles::TrackMuteRole)
        tr.mute = value.toBool();
    else
        tr.solo = value.toBool();
    // 发送快照即时换血：被屏蔽轨的 Artnet/Mapping 片段出快照，调度线程
    // ≤5ms 采纳（与 notifyClipEdited 编辑漏斗同语义；缺此调用 = 屏蔽后
    // 旧快照持续发送，Control/Mapping/Artnet 呈现"无效"）
    rebuildSendSnapshot();
    emit sceneEdited(); // 防抖自动下发（publishScene 内含音频 bus 快照刷新）
    undoCheckpoint(role == TimelineRoles::TrackMuteRole ? "轨道静音"
                                                        : "轨道独奏");
    return ok;
}

// ---------------------------------------------------------------------------
// 场景下发 / 素材同步（2026-11-16 收编为模型对外接口）：原
// MainWindow::publishMsSceneNow、msUiTimer 显示端上线追平、项目加载追平、
// 画布 publishScene/syncMedia 五处两步舞收敛于此（编排单点维护）。
// ---------------------------------------------------------------------------
bool QtTimelineModelAdapter::publishScene() {
    if (!work_) return false;
    syncModelToWorkScene();
    // timeline 音频 bus 场景快照（不依赖下发运行时——桥启动失败也刷新，
    // 节点图音频照常工作；必须在 syncModelToWorkScene 之后取值）
    if (audio_bus_) audio_bus_->updateScene(*work_);
    if (!runtime_ || !runtime_->running()) return false;
    runtime_->publishScene(*work_);
    return true;
}

QtTimelineModelAdapter::SyncMediaResult
QtTimelineModelAdapter::syncMedia() {
    SyncMediaResult res;
    if (!work_) return res;
    syncModelToWorkScene();
    if (!runtime_ || !runtime_->running()) return res;
    res.registered = runtime_->syncMedia(*work_);
    res.ok = true;
    for (const auto& r : runtime_->displayRows())
        if (r.connected && r.enabled) ++res.online;
    return res;
}

// ---------------------------------------------------------------------------
// 自动追平节流链（2026-11-16 自 MainWindow requestMsAutoPublish/
// publishMsSceneNow + 节流三件收编）——"编辑场景自动下发到 display"整链
// 在模型对外接口内闭环。间隔注入见 setAutoPublishInterval。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::requestAutoPublish() {
    if (!auto_publish_timer_) return;
    const qint64 sinceLast = last_publish_since_.isValid()
                                 ? last_publish_since_.elapsed()
                                 : -1; // 从未发过 → 立即
    if (sinceLast < 0 || sinceLast >= auto_publish_interval_ms_) {
        publishNow();             // 首发 / 距上次发布已满间隔：立即发
        return;
    }
    if (!auto_publish_timer_->isActive())
        auto_publish_timer_->start(int(auto_publish_interval_ms_ - sinceLast)); // 对齐下一拍
    // 已挂起：不动（到点自然发最新状态——发布聚合）
}

void QtTimelineModelAdapter::publishNow() {
    if (!publishScene()) return; // 未挂工作副本/runtime 未启动：静默跳过（不打点）
    last_publish_since_.restart(); // 节流基准（下次编辑距此满间隔才发下一拍）
    // 自动追平为高频常规路径，不打点（2026-11-20 用户要求取消打印）
}

// ---------------------------------------------------------------------------
// 播放头
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onSetPlayheadPos(qint64 newPlayheadPos) {
    // 1) 模型状态 + S_playheadMoved → 视图刷新（基类职责；μs 同基直传）
    BaseTimeLineModel::onSetPlayheadPos(newPlayheadPos);
    // 2) 排队 seek 转发（节流：定时器活着就只刷新 pending，最多 80ms 一发）
    pending_seek_us_ = newPlayheadPos;
    if (!seek_flush_->isActive()) seek_flush_->start();
    // 3) Tween 区"播放头处数值显示"跟随（注册表空时零开销——2026-11-05）
    refreshTweenPanelsPlayhead();
    // 3.5) Curve 专属区实时播放位置回显（CurveViewport 播放弧段/位置点）
    refreshCurvePanelsPlayhead(newPlayheadPos);
    // 4) Control 触发引擎（上升沿检测；见 updateControlTriggers 注释）
    updateControlTriggers(newPlayheadPos);
}

void QtTimelineModelAdapter::flushPendingSeek() {
    if (pending_seek_us_ < 0) return;
    const us v = pending_seek_us_;
    pending_seek_us_ = -1;
    emit seekRequestedUs(v);
}

void QtTimelineModelAdapter::setPlayheadFromRuntimeUs(std::int64_t us_total) {
    if (us_total < 0) us_total = 0;
    // 静态绑定基类：只更新模型状态+视图，绝不触发 seekRequestedUs 回环
    BaseTimeLineModel::onSetPlayheadPos(us_total);
    // Tween 区"播放头处数值显示"跟随播放回显（注册表空时零开销；
    // 播放期每帧 echo 驱动——refreshFrom 灌值走 QSignalBlocker，无写回）
    refreshTweenPanelsPlayhead();
    // Curve 专属区实时播放位置回显（播放期 40ms tick 驱动）
    refreshCurvePanelsPlayhead(us_total);
    // Control 触发引擎（播放回显与手动 seek 同一检测——语义一致）
    updateControlTriggers(us_total);
}

// ---------------------------------------------------------------------------
// 时敏发送快照（2026-11-22 治本）：全量重建 Mapping/Artnet 序列表并注入
// 调度线程。几何（start/end）取模型实时值——拖拽中 onClipGeometryChanged
// 先回写工作副本再走这里，模型即最新；业务数据（Mapping 表 / Artnet 配置）
// 取工作副本 clip_data（真相源）——与 setClipPayload 镜像同源。owner 令牌
// 每快照新建（worker 换血时撤销旧桶，新配置下一拍重推——旧 applyPayload
// releaseOutputs 同口径）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::rebuildSendSnapshot() {
    if (!send_sched_) return; // 未装配（单测/无 controller 路径）：零开销
    auto snap = std::make_shared<PlaybackSendScheduler::Snapshot>();
    // 【2026-11-25 整轨屏蔽】mute/solo 轨道的 Artnet/Mapping 片段不入快照
    // （如同轨道不存在，收端零发送）；判定 helper 与画面/音频同源
    // （SceneModel.hpp 单源）。行号 = work_ 轨序（双侧同步不变量）。
    const bool any_solo = work_ ? anySoloTrack(work_->timeline) : false;
    // messages 表解析（Mapping/Curve 共用——{"messages":[{…,type,value}]}，
    // value 持久化即表达式原文；数值/布尔载荷还原成表达式字符串）
    auto parseMessageEntries =
        [](const QJsonDocument& doc,
           std::vector<PlaybackSendScheduler::MappingEntry>& out) {
            if (!doc.isObject()) return;
            const QJsonArray arr =
                doc.object()[QStringLiteral("messages")].toArray();
            out.reserve(arr.size());
            for (const auto& v : arr) {
                const QJsonObject o = v.toObject();
                PlaybackSendScheduler::MappingEntry e;
                e.address = o[QStringLiteral("address")].toString();
                e.type    = o[QStringLiteral("type")].toString();
                const QJsonValue jv = o[QStringLiteral("value")];
                if (jv.isString())      e.expression = jv.toString();
                else if (jv.isDouble())
                    e.expression = QString::number(jv.toDouble());
                else if (jv.isBool())
                    e.expression = jv.toBool()
                        ? QStringLiteral("true")
                        : QStringLiteral("false");
                out.push_back(std::move(e));
            }
        };
    for (int row = 0; row < m_tracks.size(); ++row) {
        TrackData* td = m_tracks[row];
        if (!td) continue;
        if (work_ && row >= 0 && row < (int)work_->timeline.tracks.size() &&
            trackFiltered(any_solo, work_->timeline.tracks[row])) continue;
        for (AbstractClipModel* clip : td->clips) {
            if (!clip) continue;
            const QString type = clip->type();
            // 曲线三维分化（2026-12-07）：Curve1D/2D/3D 三插件 + 旧 "Curve"
            //（SceneLoader 载入已归一 Curve3D，此处兜底防御）
            const bool is_curve = type == "Curve3D" || type == "Curve2D" ||
                                  type == "Curve1D" || type == "Curve";
            if (type != "Mapping" && type != "Artnet" && !is_curve)
                continue;
            Clip* c = locateWorkClip(clip->clipAnchor());
            if (!c) continue; // 模型在、工作副本已删（删除中）：跳过
            if (type == "Mapping") {
                PlaybackSendScheduler::MappingSeq seq;
                seq.start_us = clip->start();
                seq.end_us   = clip->end();
                // 解析 {"messages":[...]}（坏 JSON = 空表——播放路径容错）
                const QJsonDocument doc =
                    QJsonDocument::fromJson(c->clip_data.c_str());
                parseMessageEntries(doc, seq.entries);
                snap->mappings.push_back(std::move(seq));
            } else if (is_curve) {
                // 曲线片段（2026-12-07 移植；三维分化 dim 1/2/3）：控制点 +
                // closed + messages（曲线求值在调度线程——弧长样本表由
                // worker 从控制点构建；1D 走 Fritsch-Carlson 单调插值）
                PlaybackSendScheduler::CurveSeq seq;
                seq.dim = (type == "Curve1D") ? 1 : (type == "Curve2D") ? 2 : 3;
                seq.start_us = clip->start();
                seq.end_us   = clip->end();
                const QJsonDocument doc =
                    QJsonDocument::fromJson(c->clip_data.c_str());
                if (doc.isObject()) {
                    const QJsonObject o = doc.object();
                    seq.closed =
                        o[QStringLiteral("closed")].toBool(false);
                    const QJsonArray pts =
                        o[QStringLiteral("points")].toArray();
                    seq.points.reserve(pts.size());
                    for (const auto& v : pts) {
                        const QJsonArray p = v.toArray();
                        if (p.size() < 3) continue;
                        seq.points.push_back(
                            {float(p.at(0).toDouble()),
                             float(p.at(1).toDouble()),
                             float(p.at(2).toDouble())});
                    }
                    parseMessageEntries(doc, seq.entries);
                }
                snap->curves.push_back(std::move(seq));
            } else { // Artnet
                PlaybackSendScheduler::ArtnetSeq seq;
                seq.start_us = clip->start();
                seq.end_us   = clip->end();
                const QJsonDocument doc =
                    QJsonDocument::fromJson(c->clip_data.c_str());
                if (doc.isObject()) {
                    const QJsonObject o = doc.object();
                    seq.file = o[QStringLiteral("file")].toString();
                    seq.host = o[QStringLiteral("targetHost")]
                                   .toString(QStringLiteral("192.168.1.255"));
                    seq.start_universe =
                        o[QStringLiteral("startUniverse")].toInt(0);
                }
                if (seq.host.trimmed().isEmpty())
                    seq.host = QStringLiteral("192.168.1.255");
                // 状态表桶令牌（地址唯一稳定；快照持有保活）
                seq.owner = std::make_shared<int>(0);
                snap->artnets.push_back(std::move(seq));
            }
        }
    }
    send_sched_->installSnapshot(std::move(snap));
}

// ---------------------------------------------------------------------------
// Control 触发引擎（2026-11-13）：播放头上升沿 → 逐条发送片段指令。
// 位置判定取模型（clip->start() 实时——时间轴拖动 dirty 期间也正确），
// 消息体取工作副本（业务真相源；locateWorkClip 按 clipAnchor 定位）。
// 装载期（loading_）只建立基线不触发（模型重建中位置无意义）。
// 【2026-11-22 治本】类型专属播放推进（onPlayheadAdvanced 虚钩子）退役：
// Mapping/Artnet 逐帧发送已由 PlaybackSendScheduler 独立线程直读主时钟
// 承担（SendScheduler——GUI 饥饿不再影响发送时序）；本函数只剩 Control
// 上升沿（跳变语义无逐帧要求，GUI 采样驱动足够）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::updateControlTriggers(std::int64_t now_us) {
    const std::int64_t prev = prev_playhead_us_;
    prev_playhead_us_ = now_us;
    if (prev < 0 || now_us == prev) return;   // 首拍基线 / 同值 echo
    if (loading_ || !work_) return;           // 装载期只建基线
    // 【2026-11-25 整轨屏蔽】mute/solo 轨道的 Control 片段不触发（如同
    // 轨道不存在）；判定 helper 与画面/音频同源（SceneModel.hpp 单源）。
    const bool any_solo = anySoloTrack(work_->timeline);
    for (int row = 0; row < m_tracks.size(); ++row) {
        TrackData* td = m_tracks[row];
        if (!td) continue;
        if (row < (int)work_->timeline.tracks.size() &&
            trackFiltered(any_solo, work_->timeline.tracks[row])) continue;
        // 【2026-11-15 轨道去类型化】指令片段判断跟片段走（轨道不再约束
        // 类型，指令片段可与媒体片段同轨）
        for (AbstractClipModel* clip : td->clips) {
            if (!clip) continue;
            if (clip->type() == "Control" || clip->type() == "Trigger") {
                const qint64 st = clip->start();
                if (prev < st && now_us >= st) { // 上升沿
                    Clip* c = locateWorkClip(clip->clipAnchor());
                    if (c) {
                        ms::fireControlMessages(c->control_messages);
                        std::fprintf(stderr,
                                     "control: trigger clip=%s msgs=%s\n",
                                     c->id.c_str(),
                                     c->control_messages.empty() ? "(empty)"
                                         : c->control_messages.c_str());
                        std::fflush(stderr);
                    }
                }
            }
            // 【2026-12-07 Gate→Wait/Jump 拆分】上升沿分派：Wait=暂停+武装
            //（播放键/空格续行——handlePlay 武装态清武装，wait 即暂停）；
            // Jump=不停留直接跳 marker（handleSeekTo）。（旧 Gate 串防御
            // 保留——存档归一前的极端残留；fireWaitCommand/fireJumpCommand
            // 共用 fireGateCommand 底座，按模式分派语义不变。）
            else if (clip->type() == "Wait" || clip->type() == "Gate") {
                const qint64 st = clip->start();
                if (prev < st && now_us >= st) { // 上升沿（与 Trigger 同判定）
                    if (Clip* c = locateWorkClip(clip->clipAnchor()))
                        fireWaitCommand(*c, now_us - st);
                }
            }
            else if (clip->type() == "Jump") {
                const qint64 st = clip->start();
                if (prev < st && now_us >= st) { // 上升沿（与 Trigger 同判定）
                    if (Clip* c = locateWorkClip(clip->clipAnchor()))
                        fireJumpCommand(*c, now_us - st);
                }
            }
            // 【2026-12-24 Condition】条件跳转分派：同款上升沿 + 步长护栏
            //（fail-open），求值在 fireConditionCommand（StatusContainer 现值）
            else if (clip->type() == "Condition") {
                const qint64 st = clip->start();
                if (prev < st && now_us >= st) { // 上升沿（与 Trigger 同判定）
                    if (Clip* c = locateWorkClip(clip->clipAnchor()))
                        fireConditionCommand(*c, now_us - st);
                }
            }
            // 【2026-11-22 治本→2026-11-27 退役】clip->onPlayheadAdvanced(prev,
            // now_us) 已从 BaseClass 删除——Mapping/Artnet 逐帧播放逻辑在
            // PlaybackSendScheduler 独立线程（快照直读工作副本），本链只保
            // Control 触发检测语义。
        }
    }
}

// ---------------------------------------------------------------------------
// 【2026-12-07 Wait/Jump】流控命令发射（原 Gate 单函数拆分，底座共用）：
// 上升沿 → GlobalEventBus /timeline/master/gate（控制器订阅同一地址——
// 与外部 OSC 命令同一入口，单源语义，不新增旁路）。
// 步长护栏：上升沿步长 > 250ms = 循环回绕/大步 seek 拖拽越过片段，不触发
//（演出容错取 fail-open——错过门控继续走，而非把演出冻在台上）；
// 正常播放 40ms tick 步长恒在护栏内。业务配置取工作副本 clip_data（真相源，
// 与各 Section 写回同域）；JSON 解析失败 = 保守默认。
//   Wait: {mode:"wait", timeoutUs} —— 控制器 pause+武装，GO 原地续播
//   Jump: {mode:"jump", targetUs}  —— 控制器 handleSeekTo 直跳 marker
// ---------------------------------------------------------------------------
namespace {
/// 流控底座：护栏 + clip_data 解析 + 命令发射（Wait/Jump 共用）。
/// jump_markers 非 null（Jump 专属）：【2026-12-08 活引用】targetName 按
/// 名现查 marker 现值覆盖快照 targetUs——marker 拖拽移位后跳转跟随（用户
/// 报告：拖拽后 jump 位置不更新）；匹配不到（marker 删除/改名）= 回退
/// 快照 targetUs（引用失效兜底）。
void fireFlowCommand(const Clip& c, std::int64_t step_us, const char* mode,
                     const std::vector<ms::Marker>* jump_markers = nullptr) {
    constexpr std::int64_t kFlowEdgeMaxStepUs = 250 * 1000; // 上升沿步长护栏
    if (step_us > kFlowEdgeMaxStepUs) {
        std::fprintf(stderr, "flow: jump (step %lld us > 250ms) does not trigger clip=%s\n",
                     static_cast<long long>(step_us), c.id.c_str());
        std::fflush(stderr);
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(
        QString::fromStdString(c.clip_data).toUtf8());
    const QJsonObject o = doc.object();
    qint64 target_us = static_cast<qint64>(o["targetUs"].toDouble(0.0));
    if (jump_markers) {
        const QString ref_name = o["targetName"].toString();
        if (!ref_name.isEmpty()) {
            for (const auto& m : *jump_markers) {
                if (QString::fromStdString(m.name) == ref_name) {
                    target_us = static_cast<qint64>(m.time_us);
                    break; // 按名首匹配（与面板下拉恢复同口径）
                }
            }
        }
    }
    QVariantMap cfg;
    cfg["mode"]      = QLatin1String(mode);
    cfg["targetUs"]  = target_us;
    cfg["timeoutUs"] = static_cast<qint64>(o["timeoutUs"].toDouble(0.0));
    GlobalEventBus::instance()->publishCommand(
        QStringLiteral("/timeline/master/gate"), cfg);
}
} // namespace

void QtTimelineModelAdapter::fireWaitCommand(const Clip& c, std::int64_t step_us) {
    fireFlowCommand(c, step_us, "wait");
}

void QtTimelineModelAdapter::fireJumpCommand(const Clip& c, std::int64_t step_us) {
    // 【2026-12-08 活引用】传 marker 表现查：marker 拖拽移位后跳转跟随现值
    fireFlowCommand(c, step_us, "jump",
                    work_ ? &work_->timeline.markers : nullptr);
}

// ---------------------------------------------------------------------------
// 【2026-12-24 Condition】条件跳转求值 + 发射；同日多规则化→去 per-rule
// 地址（switch…case…default）→同日按用户定案条件与值合并为单个 **JS 表
// 达式**（Condition 节点同源语法，QJSEngine 求值）。
// 上升沿快照判定（演出语义：到达该点时状态是什么就怎么走）：
//   * clip_data = {"address":"/x/y",
//                  "rules":[{"expr":"$input > 5","targetUs":us,
//                            "targetName":"…"},…],
//                  "defaultUs","defaultName"}（ConditionClipSection 序列化
//     域）；旧单条件扁平域、中间态 per-rule address 域与 v3 op+value 域
//     读入即迁移（首个地址为共享判别子；op+value 组装为等义表达式；
//     miss→default）；
//   * switch 判别子 = StatusContainer::last(address) 现值（OSC/UDP、
//     HTTP /api/command、WS、界面控件一切写入的汇聚点），求值现场注入
//     引擎全局属性 $input（Condition 节点同源）；
//   * 求值 = 条件表自上而下逐条判，首条成立者生效跳其目标；全不成立走
//     default（原 miss 语义）；地址未写入 → 该条不成立（保守 fail-safe）；
//     表达式错误/异常/非真值 → 保守不成立（对齐 Condition 节点 fail-safe）；
//   * 分支 targetUs < 0（面板哨兵"不跳转"）= 直行不跳；
//   * 活引用：命中分支 targetName 非空按名现查 marker 现值覆盖快照（Jump
//     同口径——marker 拖拽移位后跟随；匹配不到回退快照 Us）；
//   * 发射 {mode:"jump", targetUs} —— 控制器 handleSeekTo 单源执行。
// 引擎策略：QJSEngine 非线程安全——per-call 栈上创建（上升沿低频事件，
// 构造成本可忽略；免成员引擎的线程归属约束）。
// ---------------------------------------------------------------------------
namespace {

// v3 运算符域（op+value）→ v4 JS 表达式等义组装（读端迁移；与面板
// ConditionClipSection 的同名迁移同语义——改这里必须同步那边）。
// 数值走 JS 宽松比较（自动转数，NaN 比较恒 false = 旧"不可数值化不
// 成立"）；文本路径 toLowerCase 双侧（旧语义文本忽略大小写）。
QString conditionExprFromOpValue(const QString& op, const QString& value) {
    // JS 单引号字符串字面量（反斜杠/引号/换行转义）
    auto jsStr = [](const QString& s) {
        QString out = s;
        out.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
        out.replace(QLatin1Char('\''), QLatin1String("\\'"));
        out.replace(QLatin1Char('\n'), QLatin1String("\\n"));
        out.replace(QLatin1Char('\r'), QLatin1String("\\r"));
        return QStringLiteral("'%1'").arg(out);
    };
    bool ok_num = false;
    const double num = value.trimmed().toDouble(&ok_num);

    if (op == QLatin1String("==") || op == QLatin1String("!=")) {
        // 旧语义数值优先：比较值可数值化走数值比较；否则文本忽略大小写
        if (ok_num)
            return QStringLiteral("$input %1 %2")
                .arg(op, QString::number(num, 'g', 15));
        const QString met = QStringLiteral(
            "String($input).toLowerCase() == %1").arg(jsStr(value.toLower()));
        return op == QLatin1String("==") ? met
                                         : QStringLiteral("!(%1)").arg(met);
    }
    if (op == QLatin1String(">") || op == QLatin1String(">=")
        || op == QLatin1String("<") || op == QLatin1String("<=")) {
        if (!ok_num) return QStringLiteral("false"); // 不可数值化=恒不成立
        return QStringLiteral("$input %1 %2")
            .arg(op, QString::number(num, 'g', 15));
    }
    if (op == QLatin1String("contains"))
        return QStringLiteral("String($input).toLowerCase().includes(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("notcontains"))
        return QStringLiteral("!String($input).toLowerCase().includes(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("startsWith"))
        return QStringLiteral("String($input).toLowerCase().startsWith(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("endsWith"))
        return QStringLiteral("String($input).toLowerCase().endsWith(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("exists"))
        return QStringLiteral("$input !== undefined && $input !== null");
    return QStringLiteral("false"); // 未知运算符（旧存档/手改 JSON）保守不成立
}

// 单条条件求值（JS 表达式；$input = StatusContainer 现值——Condition 节点
// 同源语法。地址未写入 → 保守不成立；表达式错误/异常 → 保守不成立）
bool evalConditionExpr(QJSEngine& engine, const QString& expr,
                       const QString& address) {
    if (expr.trimmed().isEmpty()) return false; // 空表达式保守不成立
    if (address.isEmpty() || !StatusContainer::instance()->contains(address))
        return false; // 地址未写入（保守 fail-safe）
    const StatusItem it = StatusContainer::instance()->last(address);
    engine.globalObject().setProperty(QStringLiteral("$input"),
                                      engine.toScriptValue(it.value));
    const QJSValue result = engine.evaluate(expr);
    if (result.isError()) {
        std::fprintf(stderr, "flow: condition expr error: %s\n",
                     expr.left(120).toUtf8().constData());
        std::fflush(stderr);
        return false;
    }
    return result.toBool();
}

} // namespace

void QtTimelineModelAdapter::fireConditionCommand(const Clip& c,
                                                  std::int64_t step_us) {
    constexpr std::int64_t kFlowEdgeMaxStepUs = 250 * 1000; // 上升沿步长护栏
    if (step_us > kFlowEdgeMaxStepUs) {
        std::fprintf(stderr,
                     "flow: condition (step %lld us > 250ms) does not trigger clip=%s\n",
                     static_cast<long long>(step_us), c.id.c_str());
        std::fflush(stderr);
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(
        QString::fromStdString(c.clip_data).toUtf8());
    const QJsonObject o = doc.object();

    // ---- 条件表装配（v4 expr 域；旧域读入组装等义表达式）---------------------
    struct ConditionRule {
        QString address, expr, ref_name;
        qint64  target_us = -1;
    };
    // switch 判别子 = 单一共享观察地址（现行 schema 顶层 address）。中间态
    // per-rule address 域与旧扁平 statusAddress 域读入即迁移（首个非空提升）。
    const QString shared_address =
        o[QStringLiteral("address")].toString().trimmed();
    std::vector<ConditionRule> rules;
    const QJsonValue rules_v = o[QStringLiteral("rules")];
    if (rules_v.isArray()) {
        for (const QJsonValue& rv : rules_v.toArray()) {
            if (!rv.isObject()) continue;
            const QJsonObject ro = rv.toObject();
            ConditionRule r;
            r.address    = ro[QStringLiteral("address")].toString().trimmed();
            if (r.address.isEmpty()) r.address = shared_address; // 现行域回退
            // v4：expr 直读；v3（op+value 同域）：组装等义 JS 表达式
            if (ro.contains(QStringLiteral("expr"))) {
                r.expr = ro[QStringLiteral("expr")].toString();
            } else {
                r.expr = conditionExprFromOpValue(
                    ro[QStringLiteral("op")].toString(QStringLiteral("==")),
                    ro[QStringLiteral("value")].toString());
            }
            r.target_us  = static_cast<qint64>(ro["targetUs"].toDouble(-1.0));
            r.ref_name   = ro[QStringLiteral("targetName")].toString();
            rules.push_back(std::move(r));
        }
    } else if (o.contains(QStringLiteral("statusAddress"))) {
        // 旧单条件扁平域迁移（value 原为 double——转文本再组装表达式）
        ConditionRule r;
        r.address   = o["statusAddress"].toString().trimmed();
        if (r.address.isEmpty()) r.address = shared_address;
        const QJsonValue vv = o["value"];
        const QString vv_text = vv.isString()
            ? vv.toString()
            : QString::number(vv.toDouble(0.0), 'g', 15);
        r.expr      = conditionExprFromOpValue(
            o["op"].toString(QStringLiteral("==")), vv_text);
        r.target_us = static_cast<qint64>(o["metUs"].toDouble(-1.0));
        r.ref_name  = o["metName"].toString();
        rules.push_back(std::move(r));
    }
    qint64  default_us = -1;
    QString default_name;
    if (o.contains(QStringLiteral("defaultUs"))) {
        default_us = static_cast<qint64>(o["defaultUs"].toDouble(-1.0));
        default_name = o["defaultName"].toString();
    } else if (o.contains("missUs")) { // 旧未达成分支 → 未命中默认分支
        default_us = static_cast<qint64>(o["missUs"].toDouble(-1.0));
        default_name = o["missName"].toString();
    }

    // ---- 条件表自上而下逐条求值，首条成立者生效 ------------------------------
    // QJSEngine per-call 栈上创建（非线程安全——本链 GUI 线程单点调用；
    // 上升沿低频，构造成本可忽略）
    QJSEngine engine;
    int hit = -1;
    for (int i = 0; i < static_cast<int>(rules.size()); ++i) {
        if (evalConditionExpr(engine, rules[i].expr, rules[i].address)) {
            hit = i;
            break;
        }
    }
    qint64  target_us = 0;
    QString ref_name;
    if (hit >= 0) {
        target_us = rules[static_cast<std::size_t>(hit)].target_us;
        ref_name  = rules[static_cast<std::size_t>(hit)].ref_name;
        std::fprintf(stderr, "flow: condition clip=%s rule %d met\n",
                     c.id.c_str(), hit);
    } else {
        target_us = default_us; // 全不成立 = 默认分支（原 miss 语义）
        ref_name  = default_name;
        std::fprintf(stderr,
                     "flow: condition clip=%s no rule met -> default branch\n",
                     c.id.c_str());
    }
    std::fflush(stderr);
    if (target_us < 0) return; // 哨兵：该分支不跳转（继续播放）
    // 活引用：按名现查 marker 现值（Jump 同口径——marker 拖拽移位后跳转
    // 跟随现值；匹配不到 = 回退快照 targetUs 兜底）
    if (!ref_name.isEmpty() && work_) {
        for (const auto& m : work_->timeline.markers) {
            if (QString::fromStdString(m.name) == ref_name) {
                target_us = static_cast<qint64>(m.time_us);
                break; // 按名首匹配（与面板下拉恢复同口径）
            }
        }
    }
    QVariantMap cfg;
    cfg["mode"]      = QLatin1String("jump");
    cfg["targetUs"]  = target_us;
    cfg["timeoutUs"] = static_cast<qint64>(0);
    GlobalEventBus::instance()->publishCommand(
        QStringLiteral("/timeline/master/gate"), cfg);
}

// ===========================================================================
// 结构编辑：轨道/片段增删（模型 + 工作副本 双写）
// ===========================================================================
//
// 背景：QtTimeLine 的 onAddTrack/onAddClip 依赖 BasePluginLoader（宿主的
// DLL 插件体系）。两个途径打通原生交互：
//   1) 注入 WorkScenePluginLoader —— 磁盘 .plugin 扫描装载类型表（纯磁盘
//      驱动，没有 .plugin = 类型不存在），轨道列表右键 "Add Track" 子菜单
//      与 clip 创建工厂即恢复可用（修复原 getPluginLoader() 空指针崩溃
//      ——用户反馈"没有可用的轨道类型可以添加"的根因）；
//   2) 适配器覆写 onAddTrack/onDeleteTrack —— 基类只改模型行，工作副本
//      （业务真相源）由这里同步，保证 diff/补丁链路看到一致的场景。
// ---------------------------------------------------------------------------

namespace {

/// 宿主媒体类型白名单（与 QtTimelineModelAdapter::kindForType/typeForKind
/// 同步维护）。磁盘 plugin/ 目录可能混入 QtTimeLine 示例插件（Trigger 等）
/// ——它们能被 QPluginLoader 正常加载并注册进类型表（Add Item 子菜单随之
/// 出现 "Add Trigger Clip"），但宿主业务模型（AssetKind 六类、ms 回写、
/// 画布渲染）不支持：createModelForType 能造出片段却无业务闭环。故在注册
/// 前按白名单拦截。【2026-11-15 轨道去类型化】轨道不再按类型分立，此白
/// 名单的职责收敛为「Add Item 子菜单/类型表的宿主适配过滤」，与轨道无关。
/// Control（2026-11-13）：指令片段入列宿主类型——无媒体文件/无画布呈现，
/// 仅时间轴存在；消息列表存 Clip.control_messages（片段域，随场景 pb 分发）。
inline bool isHostMediaType(const QString& type) {
    return type == "Video" || type == "Image" ||
           type == "Text"  || type == "Audio" || type == "Live" ||
           type == "TestPattern" || // 测试图（2026-12-22 调试片段：程序化
                                    // 渲染无文件，有画布呈现——与 Live 同口径）
           type == "Control" || type == "Artnet" || type == "Mapping" ||
           type == "Curve" || // 曲线片段旧类型串（2026-12-07 改名 Curve3D
                              // 前的存档防御；SceneLoader 载入即归一）
           type == "Curve3D" || type == "Curve2D" || type == "Curve1D" ||
                              // 曲线片段三维分化（2026-12-07 用户定案）：
                              // 无媒体/无画布，逐帧发 OSC（数据存 Clip.clip_data）
           type == "Gate" || // 门控流控片段（2026-12-07 初版，同日拆分为
                             // Wait/Jump；旧串防御保留）——无媒体/无画布，
                             // 配置存 Clip.clip_data——与 Control 同口径放行
           type == "Wait" || type == "Jump" || // Gate 拆分（2026-12-07）：
                             // Wait=原地等待 GO；Jump=跳转 marker（用户定案）
           type == "Condition" || // 条件跳转（2026-12-24）：上升沿按
                             // StatusContainer 状态求值二分跳转——无媒体/
                             // 无画布，配置存 Clip.clip_data（Jump 同口径）
           type == "Trigger" || // Control 更名（2026-12-07 用户定案回归旧名；
                             // 旧串 "Control" 载入即归一，此处防御保留）
           type == "Minimal"; // SDK 示例类型（2026-11-27）：无媒体/无画布，
                              // 纯时间轴片段——与 Control 同口径放行，
                              // 供 sdk/templates/MinimalClip 验收加载链
}

/// 媒体插件加载器：纯磁盘驱动（无任何内置兜底——彻底解耦定案）。
///
/// 类型表完全由磁盘 plugins/TimeLine/*.plugin 驱动：QPluginLoader 按
/// ClipPlugInterface_iid 识别，插件由构建系统直接产出到
/// bin/plugins/TimeLine/（对齐节点插件 bin/plugins/DataFlow 先例）。
/// 没有对应 .plugin 文件 = 该类型不存在（Add Track 菜单不露项、
/// Add Item 落空、加载含该类型片段的场景时报类型缺失）。
/// 扫描目录（一律相对 exe 定位，对齐 display「全自含」约定）：
///   * exe 同级 plugins/TimeLine/ —— 唯一默认（开发/发布布局一致，
///     与构建输出目录同源；对齐节点插件 plugins/DataFlow 与 display 自含）
/// 诊断走 stderr（GUI 进程排障唯一可靠通道，无缓冲）。
class WorkScenePluginLoader : public BasePluginLoader {
public:
    explicit WorkScenePluginLoader(QObject* parent,
                                   const QString& plugin_dir_override = {})
        : BasePluginLoader(parent), plugin_dir_override_(plugin_dir_override) {}

    void loadPlugins() override {
        // ---- 磁盘插件扫描（*.plugin）------
        // 配置了 plugin_dir（config.ini [editor]）时只扫该目录；
        // 未配置走唯一默认 = exe 同级 plugins/TimeLine/。
        QStringList dirs;
        if (!plugin_dir_override_.isEmpty()) {
            dirs << plugin_dir_override_;
        } else {
            dirs << QCoreApplication::applicationDirPath() + "/plugins/TimeLine";
        }
        QSet<QString> seen_dirs; // 候选目录去重（不同候选可解析到同一路径）
        for (const QString& dir_path : dirs) {
            const QString clean = QDir::cleanPath(dir_path);
            if (seen_dirs.contains(clean)) continue;
            seen_dirs.insert(clean);
            const QDir plugins_dir(clean);
            if (!plugins_dir.exists()) continue;
            for (const QString& fname :
                 plugins_dir.entryList(QStringList() << "*.plugin",
                                       QDir::Files)) {
                const QString full = plugins_dir.absoluteFilePath(fname);
                // 堆分配并 parent 到 loader：QPluginLoader 栈对象析构会使
                // 插件库引用计数归零而被卸载（instance 悬垂）——本加载器
                // 与适配器同生命周期，插件库全程驻留，行为可预期。
                auto* loader = new QPluginLoader(full, this);
                QObject* instance = loader->instance();
                auto* clip_plugin = qobject_cast<ClipPlugInterface*>(instance);
                // 跳过路径统一收尾：instance() 已把插件库拉进内存，若只
                // continue 不 unload，库（及其全部依赖 DLL）会驻留到进程
                // 退出——跳过的插件越多内存浪费越大。unload 卸库 +
                // deleteLater 释放 loader（parent=this 的兜底仍在）。
                auto skip = [loader](const char* reason_fmt, auto&&... args) {
                    std::fprintf(stderr, reason_fmt, args...);
                    std::fflush(stderr);
                    loader->unload();
                    loader->deleteLater();
                };
                if (!clip_plugin) {
                    skip("plugins: 跳过 %s：%s\n",
                         qPrintable(fname),
                         qPrintable(loader->errorString()));
                    continue;
                }
                const QString type = clip_plugin->clipType();
                // 宿主媒体类型白名单：非宿主类型（QtTimeLine 示例插件
                // Trigger/Control 等）不注册——注册了轨道菜单会露出
                // "Add Trigger Track"，而宿主业务链路（ms 回写/渲染）
                // 不支持，Add Item 必然失败（"Failed to create clip
                // model"）。跳过并留痕，插件文件保留在磁盘无副作用。
                if (!isHostMediaType(type)) {
                    skip("plugins: 跳过 %s：类型 %s 非宿主媒体类型"
                         "（示例/第三方插件，宿主业务不适用）\n",
                         qPrintable(fname), qPrintable(type));
                    continue;
                }
                if (getAvailableTypes().contains(type)) {
                    skip("plugins: 跳过 %s：类型 %s 已加载\n",
                         qPrintable(fname), qPrintable(type));
                    continue;
                }
                registerPlugin(clip_plugin); // 归基类类型表（同官方磁盘插件）
                std::fprintf(stderr, "plugins: loaded %s (type=%s, %s)\n",
                             qPrintable(fname), qPrintable(type),
                             qPrintable(full));
                std::fflush(stderr);
            }
        }

        // 【2026-11-13 片段与内核彻底解耦（用户定案）】内置兜底注册已删除
        // ——类型表完全由磁盘 plugin/*.plugin 驱动：没有对应 .plugin 文件
        // = 该类型不存在（Add Track 菜单不露项、Add Item 落空、加载含该
        // 类型片段的场景时报类型缺失）。插件头不再编进主程序。
    }

private:
    QString plugin_dir_override_; ///< [editor] plugin_dir（空 = 默认候选）
};

} // namespace

// ---------------------------------------------------------------------------
// 构造：注入插件类型表（纯磁盘驱动，plugin_dir 可由 config.ini [editor]
// 覆盖）——修复右键菜单空指针崩溃 + 打通原生加轨入口
// ---------------------------------------------------------------------------
QtTimelineModelAdapter::QtTimelineModelAdapter(QObject* parent,
                                               const QString& plugin_dir)
    : BaseTimeLineModel(parent) {
    seek_flush_ = new QTimer(this);
    seek_flush_->setSingleShot(true);
    seek_flush_->setInterval(80);
    connect(seek_flush_, &QTimer::timeout,
            this, &QtTimelineModelAdapter::flushPendingSeek);

    // 自动追平节流（2026-11-16 自 MainWindow 收编）：单发定时器到点发最新
    // 状态（发布聚合）；sceneEdited（时间轴拖拽/面板写回/导入落表等模型侧
    // 编辑路径）在本类内自连节流入口——画布两路由宿主接入 requestAutoPublish。
    auto_publish_timer_ = new QTimer(this);
    auto_publish_timer_->setSingleShot(true);
    connect(auto_publish_timer_, &QTimer::timeout,
            this, &QtTimelineModelAdapter::publishNow);
    connect(this, &QtTimelineModelAdapter::sceneEdited,
            this, &QtTimelineModelAdapter::requestAutoPublish);

    // 媒体插件表（纯磁盘驱动）：loader 与片段模型都挂到适配器下
    setPluginLoader(new WorkScenePluginLoader(this, plugin_dir));
}

// ---------------------------------------------------------------------------
// 类型串 ↔ AssetKind 与显示名（三处保持一致：模型 type / id 前缀 / 中文名）
// ---------------------------------------------------------------------------
AssetKind QtTimelineModelAdapter::kindForType(const QString& type) {
    if (type == "Video") return AssetKind::Video;
    if (type == "Image") return AssetKind::Image;
    if (type == "Text")  return AssetKind::Text;
    if (type == "Audio") return AssetKind::Audio;
    if (type == "Live")  return AssetKind::Live; // 实时源（NDI/窗口/Spout/网络流）
    if (type == "Trigger") return AssetKind::Control; // 指令片段（无媒体；Control 更名 2026-12-07）
    if (type == "Control") return AssetKind::Control; // 旧类型串防御（载入已归一）
    if (type == "Artnet")  return AssetKind::Artnet;  // 灯控片段（无媒体，2026-11-15 移植）
    if (type == "Mapping") return AssetKind::Mapping; // 映射片段（无媒体，2026-11-15 移植）
    if (type == "TestPattern") return AssetKind::TestPattern; // 测试图（调试，2026-12-22）
    return AssetKind::Unknown;
}

// ---------------------------------------------------------------------------
// 片段类型 → 媒体库分类（见 makeClipPropertyPanel 前向声明处注释）
// ---------------------------------------------------------------------------
static MediaLibrary::Category categoryForKind(AssetKind kind) {
    switch (kind) {
        case AssetKind::Video: return MediaLibrary::Category::Video;
        case AssetKind::Image: return MediaLibrary::Category::Image;
        case AssetKind::Text:  return MediaLibrary::Category::Document;
        case AssetKind::Audio: return MediaLibrary::Category::Audio;
        default:               return MediaLibrary::Category::Unknown;
    }
}

const char* QtTimelineModelAdapter::kindShortName(AssetKind kind) {
    switch (kind) {
        case AssetKind::Video: return "video";
        case AssetKind::Image: return "image";
        case AssetKind::Text:  return "text";
        case AssetKind::Audio: return "audio";
        case AssetKind::Live:  return "live";
        case AssetKind::Control: return "control";
        case AssetKind::Artnet:  return "artnet";
        case AssetKind::Mapping: return "mapping";
        case AssetKind::TestPattern: return "testpattern";
        default:               return "track";
    }
}

// ---------------------------------------------------------------------------
// 新增轨道（时间轴右键）：工作副本 + 模型 双写。
// 【2026-11-15 轨道去类型化】kind = Unknown 合法（无类型轨道——Add Track
// 单项入口）；kind 仅作旧场景兼容路径的内部标记，默认名不再按类型区分，
// 统一 "Track N"（id 仍带 kindShortName 便于内部辨识）
// ---------------------------------------------------------------------------
int QtTimelineModelAdapter::addTrackWithKind(AssetKind kind) {
    if (!work_) return -1;

    // ---- 工作副本：追加 ms::Track（id 唯一化，防删轨后重名）----
    const std::string base = std::string("t-") + kindShortName(kind);
    int n = (int)work_->timeline.tracks.size() + 1;
    std::string id;
    do {
        id = base + "-" + std::to_string(n++);
    } while (std::any_of(work_->timeline.tracks.begin(),
                         work_->timeline.tracks.end(),
                         [&](const Track& t) { return t.id == id; }));

    ms::Track tr;
    tr.id   = id;
    tr.name = QString("Track %1").arg(n - 1)
                  .toStdString(); // "Track 2"（n-1：循环里先自增）
    tr.kind = kind;
    work_->timeline.tracks.push_back(tr);

    // ---- 模型：加行（与基类 onAddTrack 相同的 Model/View 通知仪式）----
    beginInsertRows(QModelIndex(), m_tracks.size(), m_tracks.size());
    auto* td     = new TrackData;
    td->type     = typeForKind(kind);
    td->name     = QString::fromStdString(tr.name);
    m_tracks.push_back(td);
    m_trackSet.insert(td);
    rebuildIndex();
    endInsertRows();

    emit sceneEdited();
    undoCheckpoint("添加轨道"); // 撤销收编（onAddTrack/addTrackWithKind 共同落点）
    return (int)work_->timeline.tracks.size() - 1;
}

// ---------------------------------------------------------------------------
// 时间轴原生入口：右键 "Add Track"（单项，2026-11-15 去类型化）→ 无类型
// 轨道；type 非空 = 旧场景兼容路径（按类型建轨，仍双写 kind 提示）
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onAddTrack(const QString& type) {
    addTrackWithKind(type.isEmpty() ? AssetKind::Unknown // 无类型轨道
                                    : kindForType(type)); // 兼容：显式类型
}

void QtTimelineModelAdapter::onDeleteTrack(int trackIndex) {
    // 先同步工作副本（基类删除会 delete TrackData，行号随后失效）
    if (work_ && trackIndex >= 0 && trackIndex < (int)work_->timeline.tracks.size())
        work_->timeline.tracks.erase(
            work_->timeline.tracks.begin() + trackIndex);
    // 基类：beginRemoveRows + 释放轨道拥有的 clip + endRemoveRows
    BaseTimeLineModel::onDeleteTrack(trackIndex);
    onUpdateTimeLineLength();

    emit sceneEdited();
    undoCheckpoint("删除轨道"); // 撤销收编（含被删轨道全部片段）
}

// ---------------------------------------------------------------------------
// 原生"添加片段"（时间轴右键 "Add Item"——工具条极简约定后的正式入口）：
// 基类用插件工厂造的是【无素材绑定】的孤立片段（asset_id 未知），此处
// 接管为"占位片段"语义，双写保持数据一致：
//   * 调基类完成 Model/View 仪式（插件造片段 + beginInsertRows 加行 +
//     ClipIdRole 编号）；
//   * 取回新片段 → 线性探测生成唯一 ms id（clip-N）→ setNoteName 回写
//     （clipAnchor = ms clip id 是本适配器的标识约定，回写/删除按它定位）；
//   * 工作副本同步 push（asset_id 置空 = 未绑定素材占位——下发补丁前由
//     EditorWindow 做 R1 前置提示，引导用户双击片段绑定媒体）；
//   * 补接几何信号（拖拽/改长 → 工作副本回写；基类只做了 watchClip，
//     不含 onClipGeometryChanged 的双写联动）。
// 用户随后【双击片段】在属性面板中点「指定媒体文件…」完成素材绑定。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onAddClip(int trackIndex, qint64 startUs,
                                       const QString& type) {
    // 防御：未挂工作副本时基类造的片段会成"孤儿"（回写无门）→ 拒绝并引导
    if (!work_) {
        std::fprintf(stderr, "adapter: native clip add failed: working copy not attached\n");
        std::fflush(stderr);
        return;
    }
    TrackData* td = (trackIndex >= 0 && trackIndex < (int)m_tracks.size())
                        ? m_tracks[trackIndex] : nullptr;
    if (!td) return; // 越界：交给基类打 qDebug（行为一致）
    // 片段类型：显式参数优先（Add Item 子菜单），回退轨道类型提示（旧场景
    // 兼容——去类型化轨道 type 串为空，此时两者皆空由基类报创建失败）
    const QString clip_type = !type.isEmpty() ? type : td->type;
    const int prev_cnt = (int)td->clips.size();

    // 基类：插件工厂造片段 + beginInsertRows/endInsertRows + ClipIdRole
    BaseTimeLineModel::onAddClip(trackIndex, startUs, clip_type);

    // 基类失败路径（插件缺失/类型未注册）不产生新行——静默放弃（无业务可写）
    if ((int)td->clips.size() <= prev_cnt) return;
    AbstractClipModel* mc = td->clips.back();

    // ---- 唯一 ms id：clip-N 线性探测（nextClipId 单点维护）----
    const std::string id = nextClipId();
    mc->setClipAnchor(QString::fromStdString(id)); // 锚点 = ms clip id（与备注名分离 2026-11-15）
    // 生命周期：基类造的片段由基类删除（onDeleteTrack/析构裸 delete），
    // 不做 setParent（避免所有权歧义）。
    // 面板工厂注入：基类造的片段同样要带自定义面板（否则双击报
    // "Cannot add a null widget"——三条创建路径统一约定）。

    // ---- Text 片段：自动创建默认文本素材并绑定（2026-11-05）----------------
    // 文本随场景 pb 分发（无文件），"双击指定媒体文件"交互对文本片段不适用
    // ——Add Item 即自动生成默认文本素材（雅黑 48px 白字"字幕文本"），
    // 用户在片段属性面板的文本区改内容/样式（写回 → sceneEdited → 下发）。
    // 【2026-11-15 去类型化】判断跟片段类型走（原按轨道类型）；其余片段
    // 保持既有占位语义（asset_id 空，双击绑文件）。
    std::string text_asset_id;
    if (clip_type == "Text") {
        Asset ta;
        ta.kind           = AssetKind::Text;
        ta.text_content   = "字幕文本";
        ta.text_font      = "MicrosoftYaHei"; // 默认字体（映射表中文兜底）
        ta.text_font_size = 48;
        ta.text_color     = 0xFFFFFF;
        // id：text-1、text-2…线性探测（对既有素材表防重；探测内核收敛）
        ta.id = uniqueAssetId("text");
        // 测量回填自然尺寸（与 makeAssetFromFile/TextMediaSource 同一
        // 渲染入口测量——三处同源，无漂移）
        const TextLayout lay =
            TextRasterizer::measure(TextRasterizer::styleFromAsset(ta));
        ta.width  = lay.width;
        ta.height = lay.height;
        work_->assets.push_back(ta);
        text_asset_id = ta.id;
        std::fprintf(stderr,
                     "adapter: text track auto-created default text asset: %s (edit content/style in"
                     "the clip property panel text area)\n", ta.id.c_str());
        std::fflush(stderr);
    }

    // ---- Live 片段：自动创建默认实况素材并绑定（2026-11-06）----------------
    // 实时源与文本同款"无文件素材"（随场景 pb 分发）——"双击指定媒体
    // 文件"交互对实况片段不适用：Add Item 即自动生成默认 Live 素材（源名
    // 空 = 等待用户在片段属性面板实况区选 NDI 源），1280x720 默认布局
    // 尺寸（画布占位；连接后用户可改片段变换适配真实分辨率）。
    std::string live_asset_id;
    if (clip_type == "Live") {
        Asset la;
        la.kind             = AssetKind::Live;
        la.live_source_name = "";      // 空 = 未选源（占位语义，produce 无帧）
        la.live_ingest      = 0;       // ndi
        la.live_latency     = 0;       // 最低延迟
        la.width            = 1280;    // 默认布局尺寸（画布占位）
        la.height           = 720;
        // id：live-1、live-2…线性探测（对既有素材表防重；探测内核收敛）
        la.id = uniqueAssetId("live");
        work_->assets.push_back(la);
        live_asset_id = la.id;
        std::fprintf(stderr,
                     "adapter: live track auto-created default live asset: %s (pick NDI source in"
                     "the clip property panel live section)\n", la.id.c_str());
        std::fflush(stderr);
    }

    // ---- TestPattern 片段：自动创建默认测试图素材并绑定（2026-12-22）------
    // 测试图与 Text/Live 同款"无文件素材"（程序化渲染随场景 pb 分发）——
    // Add Item 即自动生成默认 SMPTE 彩条素材（1920x1080），图案在
    // 片段属性面板切换（写回 → sceneEdited → 下发）。
    std::string pattern_asset_id;
    if (clip_type == "TestPattern") {
        Asset pa;
        pa.kind          = AssetKind::TestPattern;
        pa.pattern_name  = "smpte"; // 默认 SMPTE 彩条
        pa.width         = 1920;    // 帧尺寸（PatternMediaSource 渲染基准）
        pa.height        = 1080;
        // id：pattern-1、pattern-2…线性探测（对既有素材表防重；探测内核收敛）
        pa.id = uniqueAssetId("pattern");
        work_->assets.push_back(pa);
        pattern_asset_id = pa.id;
        std::fprintf(stderr,
                     "adapter: testpattern track auto-created default pattern asset: %s"
                     " (pick pattern in the clip property panel)\n", pa.id.c_str());
        std::fflush(stderr);
    }

    if (auto* sc = dynamic_cast<SceneClipModel*>(mc)) {
        if (!text_asset_id.empty())
            sc->setAssetId(QString::fromStdString(text_asset_id));
        if (!live_asset_id.empty())
            sc->setAssetId(QString::fromStdString(live_asset_id));
        if (!pattern_asset_id.empty())
            sc->setAssetId(QString::fromStdString(pattern_asset_id));
        configureClipPanel(sc, id, clip_type); // 片段类型（跟片段走）
    }

    // ---- 工作副本同步：占位片段（起点/时长按模型帧域换算回微秒）----
    // 【2026-11-18 修】trackIndex 此前只对 m_tracks 校验（1504 行）——
    // 两表同步靠各覆写路径手工双写保持，任一未来路径漏同步即越界写。
    // 改按 work_ 自身尺寸再校验（不一致时防御跳过，UI 侧不受影响）。
    if (trackIndex < 0 || trackIndex >= (int)work_->timeline.tracks.size()) {
        std::fprintf(stderr,
                     "adapter: onAddClip working-copy sync skipped: trackIndex=%d "
                     "out of range (work tracks=%d -- dual-table desync signal)\n",
                     trackIndex, (int)work_->timeline.tracks.size());
        std::fflush(stderr);
        return;
    }
    Track& tr = work_->timeline.tracks[trackIndex];
    ms::Clip c;
    c.id          = id;
    // 片段插件类型（2026-11-15 去类型化）：类型跟片段走，随场景 pb 分发
    c.type        = clip_type.toStdString();
    // 素材绑定：Text/Live/TestPattern 轨道=Add Item 自动创建的素材
    //（2026-11-09 修：此前只回填 text_asset_id，live_asset_id 漏绑——工作
    // 副本 asset_id 空 → 双击面板 findAsset 落空 → 实况区不追加 + 实况
    // 写回链路断裂）；其余轨道=未绑定占位（双击绑文件）
    c.asset_id = !text_asset_id.empty()    ? text_asset_id
                 : !live_asset_id.empty()  ? live_asset_id
                                           : pattern_asset_id;
    c.start_us    = mc->start(); // μs 同基直传（2026-11-10 微秒原生）
    // 时长 = 模型默认片段长度（μs 差值；至少 1μs 防除零/零长片段）
    c.duration_us = std::max<std::int64_t>(
        1, (std::int64_t)mc->end() - mc->start());
    tr.clips.push_back(c);

    // ---- 几何信号双写（拖拽/改长 → 工作副本回写）----
    connect(mc, &AbstractClipModel::timelinePositionChanged, this,
            [this, mc](int) { onClipGeometryChanged(mc); });
    connect(mc, &AbstractClipModel::lengthChanged, this,
            [this, mc](int) { onClipGeometryChanged(mc); });
    // 外观回写（备注名持久化 2026-11-15）：新增片段同样接——改备注名
    // → 工作副本 note + 脏置位 + sceneEdited
    connect(mc, &AbstractClipModel::appearanceChanged, this,
            [this, mc]() {
                if (loading_) return;
                if (Clip* c = locateWorkClip(mc->clipAnchor()))
                    c->note = mc->noteName().toStdString();
                dirty_clips_.insert(mc->clipAnchor().toStdString());
                emit sceneEdited();
            });

    const std::string bound_id =
        !text_asset_id.empty() ? text_asset_id : live_asset_id;
    if (bound_id.empty()) {
        std::fprintf(stderr,
                     "adapter: timeline added placeholder clip %s (track %d): no asset bound"
                     "-- double-click the clip to set a media file\n", id.c_str(), trackIndex);
    } else {
        std::fprintf(stderr,
                     "adapter: timeline added clip %s (track %d): bound %s\n",
                     id.c_str(), trackIndex, bound_id.c_str());
    }
    std::fflush(stderr);
    emit sceneEdited();
    undoCheckpoint("添加片段"); // 撤销收编（Add Item 终态；拖入路径由外层收编）
}

// ---------------------------------------------------------------------------
// 拖入媒体文件（资源管理器拖拽 → 视图 dropEvent）：
//   导入素材（hooks_.import_media：扩展名推断/入路径策略/元数据探测/入表
//   ——kind 传 Unknown 免轨道匹配【2026-11-15 轨道去类型化】）
//   → 占位片段创建（onAddClip 同链：模型行 + 工作副本 push + 面板工厂）
//   → 素材绑定（SceneClipModel 纯镜像 + 工作副本 asset_id 手写）+
//   时长联动（素材 duration_us >0 时 setEnd 直写——不设 loading_，
//   lengthChanged → onClipGeometryChanged 自动回写工作副本，与面板
//   adoptImportedAsset 链同款语义）。
// 导入失败/钩子未注入 → 纯占位（onAddClip 原语义，不阻断拖入）。
// 【2026-11-11 音频片段时长联动】旧 dropEvent 丢弃文件路径只建 1 帧占位
//   ——拖入文件实际等于什么都没干；现在拖入即绑定即真实长度（对标
//   主流 NLE：拖音频进时间轴直接出现完整长度片段）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onDropMediaFile(int trackIndex, qint64 startUs,
                                             const QString& file) {
    // 防御：与 onAddClip 同款（工作副本未挂载时无法导入/绑定）
    if (!work_) {
        std::fprintf(stderr, "adapter: drag-import failed: working copy not attached\n");
        std::fflush(stderr);
        return;
    }
    TrackData* td = (trackIndex >= 0 && trackIndex < (int)m_tracks.size())
                        ? m_tracks[trackIndex] : nullptr;
    if (!td) return; // 越界（视图已校验落点在轨道上；防御）

    // ---- 导入素材（面板导入钩子同源；失败回退占位）-----------------------
    // 【2026-11-15 轨道去类型化】kind 传 Unknown = 不做轨道匹配校验，
    // 素材种类由文件扩展名推断（探针 ext_kind 唯一事实）——任意媒体可落
    // 任意轨道；片段类型随后按素材种类映射
    Asset a;
    if (hooks_.import_media) {
        std::string err;
        a = hooks_.import_media(file, AssetKind::Unknown, err);
        if (a.id.empty()) {
            // [E1] 导入失败：不再静默留 1 帧空占位（用户误以为导入成功，
            // 播放时才发现黑屏）——失败留痕（qWarning；原宿主连接只重复
            // 打日志，信号已删）并放弃本次拖入；轨道/工作副本零副作用
            qWarning().noquote() << "ms-adapter: drag-import failed:" << file
                                 << "-" << QString::fromStdString(err);
            return;
        }
    }
    if (a.id.empty()) {
        // 钩子未注入（遗留路径）：保留原占位语义（不阻断拖入流程）
        onAddClip(trackIndex, startUs); // 纯占位（原语义；无类型信息，回退轨道提示）
        return;
    }

    // ---- 占位片段创建（模型行 + 工作副本 push + 面板工厂 + 信号接线）----
    // 片段类型 = 素材种类映射（typeForKind：Video→"Video"…）
    const QString drop_clip_type = typeForKind(a.kind);
    const int prev_cnt = (int)td->clips.size();
    // 【撤销包裹】内层 onAddClip/时长联动的收编点全部抑制，终态只在
    // 函数尾收编一条「拖入片段」（导入+建片段+绑定+时长一体）
    ++undo_suppress_;
    onAddClip(trackIndex, startUs, drop_clip_type);
    if ((int)td->clips.size() <= prev_cnt) { --undo_suppress_; return; } // 基类失败（插件缺失等）
    AbstractClipModel* mc = td->clips.back();
    const QString note = mc->clipAnchor();

    // ---- 素材绑定 + 时长联动 ---------------------------------------------
    // asset 镜像：纯写无信号（setClipAssetFromScene 同款），工作副本手写；
    // 时长：setEnd 直写（不设 loading_）→ lengthChanged →
    // onClipGeometryChanged 自动回写工作副本 duration（μs 同基直传）。
    if (auto* sc = dynamic_cast<SceneClipModel*>(mc))
        sc->setAssetId(QString::fromStdString(a.id));
    if (a.duration_us > 0)
        mc->setEnd(mc->start() + a.duration_us);
    if (Clip* c = locateWorkClip(note))
        c->asset_id = a.id;

    // 【2026-11-27 .dmx 拖入】Artnet 片段消费 clip_data.file（媒体库相对
    // 路径，ArtnetClipModel::absolutePath = MEDIA_LIBRARY_STORAGE_DIR 拼接
    // ——非 asset_id 绑定链）。拖入载荷固定来自媒体库（外部 urls 已被
    // dragEnter 拒收），绝对路径归约库内相对路径灌 payload；模型侧
    // setClipPayload 链自动重置解码器 + probeAndFitDuration 时长自适应
    //（lengthChanged → onClipGeometryChanged 回写工作副本）。
    if (drop_clip_type == QStringLiteral("Artnet")) {
        const QDir mediaRoot(AppConstants::MEDIA_LIBRARY_STORAGE_DIR);
        QString rel = mediaRoot.relativeFilePath(file);
        if (rel.startsWith(QStringLiteral("../"))) // 库外兜底：取文件名
            rel = QFileInfo(file).fileName();
        QJsonObject o;
        o[QStringLiteral("file")]          = rel;
        o[QStringLiteral("targetHost")]    = QStringLiteral("192.168.1.255");
        o[QStringLiteral("startUniverse")] = 0;
        const QString payload = QString::fromUtf8(
            QJsonDocument(o).toJson(QJsonDocument::Compact));
        mc->setClipPayload(payload);
        if (Clip* c = locateWorkClip(note))
            c->clip_data = payload.toStdString(); // 持久化事实同步
    }

    std::fprintf(stderr,
                 "adapter: dropped clip %s (track %d): import %s (duration %lld us)\n",
                 note.toStdString().c_str(), trackIndex, a.id.c_str(),
                 (long long)a.duration_us);
    std::fflush(stderr);
    --undo_suppress_;
    emit sceneEdited(); // 终态（绑定+时长）补发；onAddClip 已 emit 过占位版本
    undoCheckpoint("拖入片段"); // 撤销收编（导入+建片段+绑定+时长一条）
}

// ---------------------------------------------------------------------------
// OSC 地址拖拽落轨（2026-11-15 恢复；视图 dropEvent → 基类虚钩子）：
// onAddClip("Control") 创建片段（面板/工作副本同链）→ 定位链尾新片段把
// OSC 五元组写入 control_messages（{"messages":[{host,port,address,type,
// value}]}——OSCMessageListWidget::save() 同构，片段专属编辑区直接可编辑）。
// 空缺兜底 = 合并前 TimeLineView::applyDroppedMedia 同语义：
//   host 空 → 127.0.0.1；port 0 → 8991；type 空 → Int；value 无效 → "1"
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onDropOscAddress(int trackIndex, qint64 startUs,
                                              const OSCMessage& msg) {
    // 【撤销包裹】onAddClip 内层收编抑制，终态在函数尾收编一条
    ++undo_suppress_;
    onAddClip(trackIndex, startUs, QStringLiteral("Control"));
    TrackData* td = (trackIndex >= 0 && trackIndex < (int)m_tracks.size())
                        ? m_tracks[trackIndex] : nullptr;
    if (!td || td->clips.isEmpty()) { --undo_suppress_; return; } // 基类失败（插件缺失等）
    AbstractClipModel* mc = td->clips.back();
    Clip* c = locateWorkClip(mc->clipAnchor());
    if (!c) { --undo_suppress_; return; } // 工作副本未挂载：模型占位片段已在（基类语义兜底）

    QJsonObject m;
    m["host"]    = msg.host.isEmpty() ? QStringLiteral("127.0.0.1") : msg.host;
    m["port"]    = msg.port == 0 ? 8991 : msg.port;
    m["address"] = msg.address;
    m["type"]    = msg.type.isEmpty() ? QStringLiteral("Int") : msg.type;
    if (msg.value.typeId() == QMetaType::QVariantList) {
        m["value"] = QJsonArray::fromVariantList(msg.value.toList());
    } else {
        m["value"] = QJsonValue::fromVariant(
            msg.value.isValid() ? msg.value : QVariant(QStringLiteral("1")));
    }
    QJsonArray arr;
    arr.append(m);
    QJsonObject root;
    root["messages"] = arr;
    c->control_messages =
        QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();

    std::fprintf(stderr, "adapter: OSC drop -> Control clip %s: %s@%s:%d\n",
                 c->id.c_str(), msg.address.toStdString().c_str(),
                 m["host"].toString().toStdString().c_str(), m["port"].toInt());
    std::fflush(stderr);
    --undo_suppress_;
    emit sceneEdited(); // 终态（指令表）补发；onAddClip 已 emit 过占位版本
    undoCheckpoint("添加控制片段"); // 撤销收编（建片段+OSC 五元组一条）
}

// ---------------------------------------------------------------------------
// 原生"删除片段"覆写：工作副本先删（业务真相源）→ 基类删模型行
// （基类 delete 模型后行号/指针失效，工作副本定位必须在此之前）
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onDeleteClip(QModelIndex clipIndex) {
    // 先按 clipAnchor（= ms clip id）解析待删片段（趁模型行还有效）
    QString note;
    if (clipIndex.isValid() && clipIndex.parent().isValid()) {
        const int track_row = clipIndex.parent().row();
        if (track_row >= 0 && track_row < (int)m_tracks.size() &&
            m_tracks[track_row] && clipIndex.row() >= 0 &&
            clipIndex.row() < (int)m_tracks[track_row]->clips.size())
            note = m_tracks[track_row]->clips[clipIndex.row()]->clipAnchor();
    }

    if (!note.isEmpty() && work_) {
        const std::string id = note.toStdString();
        for (auto& tr : work_->timeline.tracks) {
            auto it = std::find_if(tr.clips.begin(), tr.clips.end(),
                                   [&id](const Clip& c) { return c.id == id; });
            if (it != tr.clips.end()) {
                tr.clips.erase(it);
                dirty_clips_.erase(id); // 脏清单同步摘除（防 sync 阶段复活）
                // 分组关系同步摘除（2026-11-27）：被删片段从所属组摘出，
                // <2 员的组整体丢弃（残留陈旧 id 会在读侧被清洗，写侧
                // 主动清保持 save 文件干净）。
                for (auto& g : work_->timeline.groups) {
                    auto m = std::find(g.member_ids.begin(),
                                       g.member_ids.end(), id);
                    if (m != g.member_ids.end())
                        g.member_ids.erase(m);
                }
                auto& gs = work_->timeline.groups;
                gs.erase(std::remove_if(gs.begin(), gs.end(),
                                        [](const ClipGroup& g) {
                                            return g.member_ids.size() < 2;
                                        }),
                         gs.end());
                emit sceneEdited();
                rebuildSendSnapshot(); // 删除 → 序列出快照（旧 owner 桶由
                                       // worker 换血撤销，末帧停止重发）
                break;
            }
        }
    }
    BaseTimeLineModel::onDeleteClip(clipIndex);
    undoCheckpoint("删除片段"); // 撤销收编（模型行删除后的终态）
}

// ---------------------------------------------------------------------------
// 片段跨轨搬移落定（2026-11-15 跨轨拖拽）：工作副本同步
// ---------------------------------------------------------------------------
// 模型行结构已由基类 moveClipToTrack 搬移完毕（拖拽中跨轨越界即触发）。
// 此处把工作副本的 Clip 对象从原轨 clips 搬到目标轨：ms id 与全部业务
// 字段（start_us/duration_us/z/绑定/控制表）不动，只改轨道归属。
// 插入按 start_us 升序保持表序（装载语义一致；渲染 z 在片段自身字段，
// 与表序无关）。几何回写链 locateWorkClip 按全局 id 全轨检索，换轨透明。
// 注意：vector 搬移会使既有 Clip* 失效——适配器全部按 locateWorkClip
// 现取指针（与删除路径同款约定），面板闭包在拖拽中不存在。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onClipTrackChanged(AbstractClipModel* clip,
                                                int fromTrack, int toTrack) {
    Q_UNUSED(fromTrack); // 摘除按 id 全轨检索（防模型/工作副本轨序漂移误删）
    if (loading_ || !work_ || !clip)
        return;
    const std::string id = clip->clipAnchor().toStdString();
    if (id.empty() || toTrack < 0 ||
        toTrack >= (int)work_->timeline.tracks.size())
        return;

    // 原轨摘除（全轨检索定位）
    Clip moved;
    bool found = false;
    for (auto& tr : work_->timeline.tracks) {
        auto it = std::find_if(tr.clips.begin(), tr.clips.end(),
                               [&id](const Clip& c) { return c.id == id; });
        if (it != tr.clips.end()) {
            moved = std::move(*it);
            tr.clips.erase(it);
            found = true;
            break;
        }
    }
    if (!found)
        return; // 不在工作副本（防御；理论不可达）

    // 目标轨按 start_us 升序插入
    auto& dst = work_->timeline.tracks[toTrack];
    auto pos = std::lower_bound(dst.clips.begin(), dst.clips.end(),
                                moved.start_us, [](const Clip& c, qint64 s) {
                                    return c.start_us < s;
                                });
    dst.clips.insert(pos, std::move(moved));
    emit sceneEdited();
    undoCheckpoint("跨轨移动"); // 撤销收编（轨道归属变化）
}

// ---------------------------------------------------------------------------
// 片段分组（2026-11-27 用户定案：REAPER 式轻量关系语义）---------------------
// 组只是片段间的关系表（无时间框/无视觉块），唯一事实源 = work_->timeline
// .groups。三消费点：Ctrl+G 切换（本函数）、选中/拖拽联动（视图侧经
// groupMemberIdsOf/clipIndexById 查询）。组变更走离散收编三连（与删片段
// 同款）：sceneEdited（保存脏标记）+ rebuildSendSnapshot（快照含 groups
// 序列化——求值端零感知但快照字段全量重建保持一致）+ undoCheckpoint。
// ---------------------------------------------------------------------------
QStringList QtTimelineModelAdapter::groupMemberIdsOf(const QString& clipId) const {
    QStringList out;
    if (!work_ || clipId.isEmpty())
        return out;
    const std::string id = clipId.toStdString();
    for (const auto& g : work_->timeline.groups) {
        if (std::find(g.member_ids.begin(), g.member_ids.end(), id) !=
            g.member_ids.end()) {
            for (const auto& m : g.member_ids)
                out << QString::fromStdString(m);
            break; // 一片段至多属一组（REAPER 平面分组语义）
        }
    }
    return out;
}

void QtTimelineModelAdapter::toggleGroupOfClips(const QStringList& clipIds) {
    if (!work_ || loading_ || clipIds.isEmpty())
        return;

    // 选中片段 id 表（clipAnchor = ms clip id，与 member_ids 同域）
    std::vector<std::string> want;
    want.reserve(clipIds.size());
    for (const QString& q : clipIds)
        want.push_back(q.toStdString());
    // 任一选中片段已属某组 → 本次 Ctrl+G = 解除；全部无组 = 建组
    auto touchesWant = [&want](const ClipGroup& g) {
        for (const auto& id : want)
            if (std::find(g.member_ids.begin(), g.member_ids.end(), id) !=
                g.member_ids.end())
                return true;
        return false;
    };
    auto& gs = work_->timeline.groups;
    const bool anyGrouped = std::any_of(gs.begin(), gs.end(),
                                        [&touchesWant](const ClipGroup& g) {
                                            return touchesWant(g);
                                        });

    if (anyGrouped) {
        // 解除：选中片段从所属组摘出；未选中的组员保留成组；
        // 摘后 <2 员的组整体丢弃（单员组无关系语义，等同散组）。
        for (auto& g : gs) {
            if (!touchesWant(g)) continue;
            g.member_ids.erase(
                std::remove_if(g.member_ids.begin(), g.member_ids.end(),
                               [&want](const std::string& m) {
                                   return std::find(want.begin(), want.end(), m) !=
                                          want.end();
                               }),
                g.member_ids.end());
        }
        gs.erase(std::remove_if(gs.begin(), gs.end(),
                                [](const ClipGroup& g) {
                                    return g.member_ids.size() < 2;
                                }),
                 gs.end());
        emit sceneEdited();
        rebuildSendSnapshot();
        undoCheckpoint("解除分组");
    } else {
        if (clipIds.size() < 2)
            return; // 单片段建组无关系语义（REAPER 同款防御）
        ClipGroup g;
        int next = 1; // 组 id 查重推进（uniqueAssetId 同款，前缀 group-）
        for (;;) {
            const std::string cand = "group-" + std::to_string(next++);
            bool clash = false;
            for (const auto& e : gs)
                if (e.id == cand) { clash = true; break; }
            if (!clash) { g.id = cand; break; }
        }
        g.member_ids = std::move(want);
        gs.push_back(std::move(g));
        emit sceneEdited();
        rebuildSendSnapshot();
        undoCheckpoint("创建分组");
    }
}

QModelIndex QtTimelineModelAdapter::clipIndexById(const QString& clipId) {
    if (clipId.isEmpty())
        return {};
    if (AbstractClipModel* clip = findClipModelByAnchor(clipId.toStdString()))
        return indexForClip(clip); // 模型内 O(1) 反查；查无 = 无效索引
    return {};
}

QSet<QString> QtTimelineModelAdapter::groupedClipIds() const {
    QSet<QString> out;
    if (!work_)
        return out;
    for (const auto& g : work_->timeline.groups)
        for (const auto& m : g.member_ids)
            out.insert(QString::fromStdString(m));
    return out;
}

// ---------------------------------------------------------------------------
// 轨道重排 → 工作副本轨道序同步（2026-11-15，跨轨拖拽前置修复）
// ---------------------------------------------------------------------------
// 基类 onMoveTrack 只重排模型 m_tracks；工作副本轨道序此前从不跟随——
// addTrack/deleteTrack/clip 跨轨搬移都按「模型轨 row = work_ 轨 row」
// 索引平行定位，重排后该不变量断裂（删轨会踩错 work_ 行）。此处补齐：
// 两表同语义落位（QList::move 与 erase+insert 的落定行号一致）。
// ---------------------------------------------------------------------------
void QtTimelineModelAdapter::onMoveTrack(int sourceRow, int targetRow) {
    if (work_ && sourceRow >= 0 &&
        sourceRow < (int)work_->timeline.tracks.size() && targetRow >= 0 &&
        targetRow < (int)work_->timeline.tracks.size() && sourceRow != targetRow) {
        auto& v     = work_->timeline.tracks;
        Track moved = std::move(v[sourceRow]);
        v.erase(v.begin() + sourceRow);
        v.insert(v.begin() + targetRow, std::move(moved));
        emit sceneEdited();
        undoCheckpoint("移动轨道"); // 撤销收编（轨道重排）
    }
    BaseTimeLineModel::onMoveTrack(sourceRow, targetRow);
}

} // namespace ms
