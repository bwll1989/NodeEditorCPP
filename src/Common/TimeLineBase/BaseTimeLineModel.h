#ifndef BASETIMELINEMODEL_H
#define BASETIMELINEMODEL_H

#include <QAbstractItemModel>
#include <unordered_set>
#include <unordered_map>
#include "AbstractClipModel.hpp"
#include <string>
#include <QMimeData>
#include <QIODevice>
#include <algorithm>
#include <QList>
#include <QJsonArray>
#include "TimeLineDefines.h"
#include "TimeLineStyle.h"
#include <QFile>
#include <QJsonDocument>
#include "BasePluginLoader.h"
#include "TimelineExports.hpp"
#include "Common/AppConfig/TimeCodeDefines.h"
using namespace QtTimeline;
// OSC 地址拖拽落轨钩子参数（AppConfig 轻量 struct；此处前向声明即可——
// 内联默认实现不解引用，调用方/覆写方各自 include OSCMessage.h 拿完整类型）
struct OSCMessage;
struct TrackData {
    QString type;
    QString name;
    // 修改前: QVector<std::unique_ptr<AbstractClipModel>> clips;
    // 修改后: 使用 QList 替代 QVector
    QList<AbstractClipModel*> clips;
    // 按 start 排序的片段下标。只用于视口裁剪，不改变 clips 的绘制顺序。
    QList<int> clipsByStart;
    qint64 maxClipSpan = 0; ///< μs 域（>35.8min 片段 int 回绕为负——2026-11-18 修）
    // 轨道展开态 bool expanded（2026-11-06 轨道展开）已退役（2026-11-15
    // 折叠功能整体移除）：行高恒 trackHeight，无 per-row 展开态。
    // ---- 轨道音频 mute/solo（2026-11-25）---------------------------------
    // 只作用于音频选配（ms::audio::buildVoices 过滤），画面不受影响。
    // 权威事实在 ms::Track（work_，随场景 pb 分发）——本侧仅 UI 镜像，
    // 回写链：setData(TrackMuteRole/TrackSoloRole) → adapter 同步 work_。
    // solo 优先于 mute（任一轨 solo = 仅 solo 轨出声，Premiere 语义）。
    bool mute = false;
    bool solo = false;
};
// TimelineModel类继承自QAbstractItemModel
class NODE_TIMELINE_PUBLIC BaseTimeLineModel : public QAbstractItemModel
{
    Q_OBJECT
public:
    // 构造函数
    BaseTimeLineModel(QObject* parent = nullptr);

    ~BaseTimeLineModel();
    //获取当前播放位置
    virtual qint64 getPlayheadPos() const;
    /**
     * 获取索引
     * @param int row 行
     * @param int column 列
     * @param QModelIndex parent 父索引
     * @return QModelIndex 索引
     */
    virtual QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    /**
     * 获取父索引
     * @param const QModelIndex &child 子索引
     * @return QModelIndex 父索引
     */
    virtual QModelIndex parent(const QModelIndex &child) const override;
    /**
     * 获取行数
     * @param const QModelIndex &parent 父索引
     * @return int 行数 
     */
    virtual int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    /**
     * 获取列数
     * @param const QModelIndex &parent 父索引
     * @return int 列数
     */
    virtual int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    /**
     * 获取数据
     * @param const QModelIndex &index 索引
     * @param int role 角色
     * @return QVariant 数据
     */
    virtual QVariant data(const QModelIndex &index, int role) const override;
    /**
     * 设置数据
     * @param const QModelIndex &index 索引
     * @param const QVariant &value 值
     * @param int role 角色
     * @return bool 是否设置成功
     */
    virtual bool setData(const QModelIndex &index, const QVariant &value, int role) override;
    /**
     * 获取支持的拖放操作
     * @return Qt::DropActions 支持的拖放操作
     */
    Qt::DropActions supportedDropActions() const override;
    /**
     * 获取项目标志
     * @param const QModelIndex &index 索引
     * @return Qt::ItemFlags 项目标志
     */
    // 获取项目标志
    Qt::ItemFlags flags(const QModelIndex &index) const ;
    /**
     * 获取轨道数量
     * @return int 轨道数量
     */
    /**
     * 获取插件加载器
     * @return BasePluginLoader* 插件加载器
     */
    BasePluginLoader* getPluginLoader() const ;

    // ---- 轨道行几何（两视图同源同规则）--------------------------------------
    // 行高唯一权威：恒 = trackHeight（2026-11-15 轨道折叠退役，per-row 展开行
    // 不复存在；前缀和入口保留=行几何唯一权威，未来 per-row 高度仍走此处）。
    // Timeline/TrackList 两视图的绘制/命中/滚动全部经由本组函数，禁止再直接
    // 读写 trackHeight 乘除行号——左右对齐由"同一数据源"保证。
    /// 行高（恒 = trackHeight；越界行同值）
    int trackRowHeight(int row) const;
    /// 行顶在【内容坐标】的 y（不含 contentTop；= 前面各行高之和）
    int trackRowY(int row) const;
    /// 内容 y（相对行区顶部，不含 contentTop）→ 行号；越界 = -1
    int trackRowAt(int contentY) const;
    /// 全部行高之和（updateScrollBars 用）
    int totalTracksHeight() const;

    // 设置插件加载器
    void setPluginLoader(BasePluginLoader* loader) ;

    virtual TimeCodeType getTimeCodeType() const
    {
        return TimeCodeType::PAL;
    }

    virtual void setTimeCodeType(TimeCodeType type)
    {
        m_timeCodeType=type;
    }
signals:
    /**
     * @brief 播放头位置变化信号
     * @details
     * 播放头不是 Model/View 树中的某一行数据，因此不适合用 dataChanged 表达。
     * 保留此信号供 Timeline/TrackList 的标题区域轻量刷新使用。
     */
    void S_playheadMoved(qint64 frame); //播放头位置（μs）

    /**
     * @brief 时间线总长度变化信号
     * @details
     * 总长度是聚合值（由所有 clip 的 end 取 max 计算），不对应某一行的直接字段。
     */
    void S_LengthChanged(qint64 length);

    /// 【标记点 2026-12-07】标记表变化（增删/移位/装载灌值后）——
    /// 视图旗标重绘 + Jump 面板下拉刷新数据源
    void markersChanged();
public slots:
    //时间轴长度变化槽函数
    virtual qint64 onUpdateTimeLineLength();
    //设置播放头位置槽函数
    virtual void onSetPlayheadPos(qint64 newPlayheadPos);
    //通过轨道索引和开始帧添加片段。【2026-11-15 轨道去类型化】type 参数：
    //显式指定片段插件类型（"Video"…，来自 Add Item 子菜单选择）；空 =
    //旧行为，回退轨道类型串 track->type（轨道类型约束已退役，装载旧场景
    //时轨道仍带类型提示，兼容不受影响）
    virtual void onAddClip(int trackIndex,qint64 startUs,
                           const QString& type = QString());
    // 拖入媒体文件（资源管理器拖拽 dropEvent 唯一入口）。默认实现=纯占位
    // 片段（忽略文件——与旧 dropEvent 行为一致）；适配层覆写完成
    // "导入素材+绑定+按素材时长设长"（2026-11-11 音频片段时长联动）。
    virtual void onDropMediaFile(int trackIndex, qint64 startUs, const QString& file) {
        onAddClip(trackIndex, startUs); // 基类默认：无导入能力的模型走占位语义
    }
    // OSC 地址拖拽落轨（2026-11-15 恢复）：OSCMessageListWidget 卡片 /
    // DefaultTimeLineToolBar 控件拖出 application/x-osc-address mime →
    // 时间轴生成 Control 片段（合并前 Trigger 语义）。默认实现=纯占位
    // Control 片段（忽略消息载荷）；适配层覆写把 OSC 五元组写入片段
    // control_messages（随场景 pb 分发，OSCMessageListWidget save/load
    // 兼容格式）。
    virtual void onDropOscAddress(int trackIndex, qint64 startUs,
                                  const OSCMessage& msg) {
        Q_UNUSED(msg);
        onAddClip(trackIndex, startUs, QStringLiteral("Trigger"));
    }
    //删除片段槽函数
    virtual void onDeleteClip(QModelIndex clipIndex);
    //通过类型添加轨道槽函数
    virtual void onAddTrack(const QString& type);
    //删除轨道槽函数
    virtual void onDeleteTrack(int trackIndex);
    //移动轨道槽函数
    virtual void onMoveTrack(int sourceRow, int targetRow);

    // 片段跨轨搬移（2026-11-15 跨轨拖拽）：把 clip 从当前轨道搬到
    // targetTrackRow（结构化 beginMoveRows 通知，持久索引自动跟随）。
    // 同轨调用为无害 no-op 返回 true；轨道去类型化后无类型约束，
    // 任意片段可落任意轨。返回 false = clip 无效/索引失真/参数越界。
    bool moveClipToTrack(AbstractClipModel* clip, int targetTrackRow);

    // ---- 片段分组（2026-11-27 用户定案：REAPER 式轻量关系语义）--------
    // 组不是实体容器，只是片段间的关系：Ctrl+G 建组/解组、组内选中联动、
    // 拖拽联动（拖一个全组同位移平移）。无时间框/无视觉块，组员可跨轨。
    // 三接口默认 no-op（无分组能力的模型自然退化为无组行为）；
    // 适配层覆写以 ms::Timeline.groups 为唯一事实源。
    /// clipId 所属组的全体成员 id（含自身）；不在组 = 空表
    virtual QStringList groupMemberIdsOf(const QString& /*clipId*/) const {
        return {};
    }
    /// Ctrl+G 切换语义：选中片段均无组 → 合建新组；任一已组 → 全部摘出
    virtual void toggleGroupOfClips(const QStringList& /*clipIds*/) {}
    /// clip id → 模型索引（组内选中联动/拖拽联动定位组员用）；查无 = 无效索引
    virtual QModelIndex clipIndexById(const QString& /*clipId*/) {
        return {};
    }
    /// 全部分组成员 id 并集（分组徽标绘制数据源，一次取全体避免逐片段查询）
    virtual QSet<QString> groupedClipIds() const { return {}; }

public:
    // ---- 时间轴标记点（2026-12-07）：标尺命名书签，Jump 片段目标源 ------
    // 运行时容器在本模型；持久化 = ms::Timeline.markers（适配器经
    // onMarkersChanged 钩子写回工作副本 + sceneEdited 进下发/undo 链）。
    // 注：public 段（slots 区不容 struct/非槽成员——moc "Not a signal
    // or slot declaration"）。
    struct TimelineMarker {
        QString id;         ///< 全局唯一 id
        QString name;       ///< 显示名（默认 M+序号，可后续改名）
        qint64  timeUs = 0; ///< 标记位置（μs，≥0）
    };
    /// 标记点表（只读；旗标渲染/Jump 面板下拉数据源）
    const QList<TimelineMarker>& markers() const { return m_markers; }
    /// 打点：自动 id + 默认名（M+序号防重）；返回新 marker id
    QString addMarker(qint64 timeUs, const QString& name = QString());
    /// 删除标记（按 id；查无 = no-op）
    void removeMarker(const QString& id);
    /// 移动标记（后续拖拽/数值编辑用；查无 = no-op）
    void moveMarker(const QString& id, qint64 timeUs);
    /// 装载灌值（loadSceneToModel 专用：整体替换、只发 markersChanged、
    /// 不触发 onMarkersChanged 回写——数据源即工作副本，无回环）
    void setMarkers(const QList<TimelineMarker>& list);

    // 拖拽期间只改片段几何，松手后再排序、重算长度并发出 dataChanged。
    // undoLabel（2026-11-26 拖拽真会话）：本次交互的撤销描述（"移动片段"
    // /"裁边片段"，view 传参）——基类仅透传；宿主模型（adapter）虚分派
    // override 后接 SceneHistory 会话（begin 冻结基线/end 一条历史收口）。
    virtual void beginInteractiveGeometryChange(
        AbstractClipModel* clip,
        const QString& undoLabel = tr("移动片段"));
    virtual void endInteractiveGeometryChange();
    void syncInteractiveClipOrder();

protected:
    /**
     * @brief 通过 clip 指针反查其在模型中的索引
     * @details
     * ClipTimePanel 会直接调用 AbstractClipModel::setStart/setEnd 等修改片段。
     * 为了让 View 能走 Qt 标准路径刷新，这里提供从 clip 指针构建 QModelIndex 的能力，
     * 以便在监听到 clip 的信号后发出 dataChanged。
     */
    QModelIndex indexForClip(AbstractClipModel* clip) const;

    struct ClipLocation {
        int trackRow = -1;
        int clipRow = -1;
        qint64 end = 0;
    };

    // 增删轨道或片段后重建，供 parent/data/indexForClip 做 O(1) 查询
    void rebuildIndex();
    void rebuildTrackClipOrder(TrackData* track);
    // 片段换轨落定后的宿主通知钩子（模型行结构已变更、索引已重建）。
    // 适配层覆写以同步工作副本轨道归属；同轨调用（no-op）不触发。
    virtual void onClipTrackChanged(AbstractClipModel* /*clip*/,
                                    int /*fromTrack*/, int /*toTrack*/) {}
    void noteClipGeometryChanged(AbstractClipModel* clip);
    void watchClip(AbstractClipModel* clip);
    void queueClipGeometryNotify(AbstractClipModel* clip);
    void flushClipGeometryNotify();
    // 新终点超过当前总长时直接更新。只有原来的最大终点变小才重扫。
    void applyLengthChange(qint64 oldEnd, qint64 newEnd);
    bool isTrackPointer(void* ptr) const;
    /// 【标记点 2026-12-07】标记表变更宿主钩子（add/remove/move 后触发；
    /// setMarkers 装载路径不触发）。适配器覆写：写回工作副本 ms::Timeline.
    /// markers + sceneEdited（进下发/undo 链）。
    virtual void onMarkersChanged() {}

    //插件加载器
    BasePluginLoader* m_pluginLoader; // 插件加载器
    /**
     * 获取轨道
     * @param int index 轨道索引
     * @return TrackData 轨道
     */
    // 修改前: QVector<std::unique_ptr<TrackData>> m_tracks;
    // 修改后: 使用 QList 替代 QVector
    QList<TrackData*> m_tracks;

    // 【标记点 2026-12-07】标尺命名书签运行时容器（装载灌值/增删改见
    // markers()/addMarker 等；持久化经适配器 onMarkersChanged 钩子）
    QList<TimelineMarker> m_markers;

    /**
     * P4（timeline-draw-zoom-review）：行几何前缀和缓存（懒重建）。
     * m_rowPrefixY[i] = 前 i 行高之和（size = 行数+1）。行展开/增删/
     * 移动/清空时置脏，下次查询一次 O(n) 重建，此后查询 O(1)——
     * 百级轨道工程 drawTracks 单帧 O(n²) 的行几何求值降为 O(n)。
     */
    mutable std::vector<int> m_rowPrefixY;
    mutable bool m_rowPrefixDirty = true;
    void invalidateRowPrefix() const { m_rowPrefixDirty = true; }
    void ensureRowPrefix() const;

    std::unordered_map<AbstractClipModel*, ClipLocation> m_clipLocation;
    std::unordered_set<TrackData*> m_trackSet;
    bool m_deferGeometryNotify = false;
    AbstractClipModel* m_interactiveClip = nullptr;
    qint64 m_interactiveOriginalEnd = 0; ///< μs 域（2026-11-18 int 截断修复）
    bool m_geometryNotifyQueued = false;
    QList<AbstractClipModel*> m_pendingGeometryClips;

    qint64 m_currentFrame = 0; // 播放头位置（μs）

    qint64 m_lengthFrame = 0; // 时间轴总时长（μs）

    ClipId m_clipNextId=0;

    TimeCodeType m_timeCodeType=TimeCodeType::PAL;
};
#endif // TIMELINEMODEL_H

