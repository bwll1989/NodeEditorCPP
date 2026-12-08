#include "BaseTimeLineView.h"
#include <QMenu>
#include <QAction>
#include <QPainterPath>
#include <QtMath>
#include <QTimer>
#include <QMimeData>
#include <algorithm>
#include "DefaultTimeLineToolBar.h"
#include "Common/AppConfig/OscAddressMimeUtil.hpp" // OSC 地址 mime 编解码（header-only；OSC drag → Control 落轨）
#include "Common/AppConfig/MediaImportMimeUtil.hpp" // 媒体库导入 mime（header-only；2026-11-20 拖拽通道收口）

namespace {
// 2026-11-11 极限缩放加固：frameLo/Hi 是 μs 域时间量（pointToFrame 返回
// qint64）——缩到最小时视口右缘反算可达 1.6e10 μs（4.4h），超出 int 域
// （μs 进 int 即雷），截断后命中/绘制过滤窗口错乱。参数与内部值全 qint64。
void clipRowsInFrameRange(const TrackData* track, qint64 frameLo, qint64 frameHi, QList<int>& rows)
{
    rows.clear();
    if (!track)
        return;

    const int clipCount = track->clips.size();
    if (clipCount <= 0)
        return;

    auto overlaps = [&](int row) {
        AbstractClipModel* clip = track->clips[row];
        return clip && clip->end() >= frameLo && clip->start() <= frameHi;
    };

    if (track->clipsByStart.size() != clipCount) {
        for (int row = 0; row < clipCount; ++row) {
            if (overlaps(row))
                rows.push_back(row);
        }
        return;
    }

    const qint64 minStart = frameLo - qMax(0, track->maxClipSpan);
    const QList<int>& order = track->clipsByStart;
    const auto first = std::lower_bound(order.begin(), order.end(), minStart, [track](int row, qint64 value) {
        const AbstractClipModel* clip = track->clips[row];
        return (clip ? clip->start() : 0) < value;
    });
    const auto last = std::upper_bound(order.begin(), order.end(), frameHi, [track](qint64 value, int row) {
        const AbstractClipModel* clip = track->clips[row];
        return value < (clip ? clip->start() : 0);
    });
    for (auto it = first; it != last; ++it) {
        if (overlaps(*it))
            rows.push_back(*it);
    }
    std::sort(rows.begin(), rows.end());
}
}
BaseTimelineView::BaseTimelineView(BaseTimeLineModel *viewModel, QWidget *parent)
        : Model(viewModel), QAbstractItemView{parent}
    {
        setObjectName("TimelineView");
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setVerticalScrollBarPolicy(Qt:: ScrollBarAlwaysOff);
        setModel(Model);
        horizontalScrollBar()->setSingleStep(10);
        horizontalScrollBar()->setPageStep(100);
        verticalScrollBar()->setSingleStep(trackHeight);
        verticalScrollBar()->setPageStep(trackHeight * 5);
        viewport()->setMinimumHeight(trackHeight + rulerHeight + toolbarHeight);
        // setMinimumHeight(trackHeight + rulerHeight + toolbarHeight);

        /**
         * @brief 选择模型说明
         * @details
         * 本视图不再在构造函数里创建 selectionModel。
         * - 由 BaseTimelineWidget 统一创建共享 QItemSelectionModel，并同时注入到 TrackListView 与 TimelineView。
         * - 这样可以保证“选择状态”只有一份，避免绑定链路复杂、状态不同步。
         */
        setSelectionMode(QAbstractItemView::SingleSelection);
        setSelectionBehavior(QAbstractItemView::SelectItems);
        setMouseTracking(true);
        // 确保有选择模型
        setEditTriggers(QAbstractItemView::AllEditTriggers);
        setAutoScroll(true);
        setAutoScrollMargin(5);
        setAcceptDrops(true);
        // setDragEnabled(true);

    // 连接循环播放信号

        installEventFilter(this);

        // ========== 新增：初始化重绘合并定时器 ==========
        m_redrawCoalesceTimer = new QTimer(this);
        m_redrawCoalesceTimer->setSingleShot(true);
        connect(m_redrawCoalesceTimer, &QTimer::timeout, this, [this]() {
            performRedraw();
        });
        // ========== 新增结束 ==========

        // ========== 边缘自动横滚定时器（2026-11-10 滚动体感修复）==========
        // 定时器驱动而非逐事件立即滚：真实拖拽 50ms 步进一次、体感流畅，
        // 且合成事件（sendEvent 不进事件循环）不会触发定时器 → 单测零干扰。
        m_edgeScrollTimer = new QTimer(this);
        m_edgeScrollTimer->setInterval(50);
        connect(m_edgeScrollTimer, &QTimer::timeout, this, [this]() {
            // 非拖拽中或已离缘 → 停止。离缘时 handleMouseDrag 已置 0，这里兜底。
            // U4：播放头拖拽（m_playheadSelected，不设 m_interactiveDrag）
            // 也复用本定时器，停止条件相应放宽。
            if ((!m_interactiveDrag && !m_playheadSelected) || m_edgeScrollDir == 0) {
                m_edgeScrollTimer->stop();
                return;
            }
            QScrollBar* hb = horizontalScrollBar();
            // 拖拽中模型 defer 通知 → range 落后于期望落点，需要时实时扩展；
            // 松手 performRedraw 会按模型真值重算 range 覆盖。
            const int vw = viewport()->width();
            const int desiredMax = hb->value() + vw;
            if (hb->maximum() < desiredMax)
                hb->setRange(0, desiredMax);
            // U5：步长已并入 m_edgeScrollDir（±12/±24/±36 深度分档）
            hb->setValue(qBound(hb->minimum(), hb->value() + m_edgeScrollDir,
                                hb->maximum()));
            // U4：播放头拖拽复用时，滚动后播放头保持压在鼠标下
            //（时刻 = 鼠标下的新内容时刻，与 handleMouseDrag 同口径）
            if (m_playheadSelected)
                movePlayheadToFrame(pointToFrame(std::max(0, m_mouseEnd.x() + scrollX())));
        });
        // ========== 新增结束 ==========

        // ========== P5：连续滚轮缩放合并窗口（timeline-draw-zoom-review）==========
        m_zoomCoalesceTimer = new QTimer(this);
        m_zoomCoalesceTimer->setSingleShot(true);
        m_zoomCoalesceTimer->setInterval(60);
        connect(m_zoomCoalesceTimer, &QTimer::timeout, this, [this]() {
            if (m_pendingSteps == 0.0)
                return;
            // 2026-11-16 终版缩放语义：对数域加法步进——每步 ratio 步长恒定
            //（视觉倍率恒定 ×1.1），钳制 [0,1] 即两端限制；钳住后多余步数
            // 直接丢弃，回滚从钳制值正常步进（乘法累积的"缩过头隐藏乘积"
            // 导致的"动的越多回来越慢"根除）。
            const double step = qLn(1.1)
                / qLn(static_cast<double>(m_baseTimeScale) / m_minTimescale);
            currentScale = qBound(0.0, currentScale + m_pendingSteps * step, 1.0);
            setScaleAtPx(currentScale, m_pendingZoomAnchorPx);
            m_pendingSteps = 0.0;
        });
        // ========== 新增结束 ==========

        // 从当前属性应用颜色，支持 QSS 的 qproperty- 语法
        applyStyleFromProperties();
    }

BaseTimelineView::~BaseTimelineView()
{
    finishClipDrag();
    delete m_toolbar;
    // delete timer;

}

void BaseTimelineView::initToolBar(DefaultTimeLineToolBar* new_toolbar)
{
    m_toolbar=new_toolbar;
    m_toolbar->setFixedHeight(toolbarHeight-6);
    // 设置工具栏位置
    m_toolbar->move(4, 4);

    // 【Add Track 2026-11-20】工具栏新增轨道按钮 → 模型虚钩子（无类型
    // 轨道，轨道列表右键菜单同接口）。点击时现取 getModel()——本调用点
    // 构造序上 model 已传入；空指针防御只为视图复用安全。
    connect(m_toolbar, &DefaultTimeLineToolBar::addTrackClicked, this, [this]() {
        if (BaseTimeLineModel* model = getModel())
            model->onAddTrack(QString());
    });

}

QRect BaseTimelineView::visualRect(const QModelIndex &index) const
{
    /**
     * @brief 获取索引在 viewport 内的可视矩形
     * @details
     * 与 TrackListView 保持一致：以滚动条 value 为唯一真值来源计算偏移，
     * 避免 m_scrollOffset 缓存状态与滚动条不同步导致命中测试/绘制错位。
     */
    const QPoint offset(horizontalScrollBar()->value(), verticalScrollBar()->value());
    return itemRect(index).translated(-offset);
}

 QModelIndex BaseTimelineView::indexAt(const QPoint &point) const
    {
        /**
         * 函数说明：根据鼠标点返回对应的模型索引
         * - 原逻辑：优先命中轨道，再命中该轨道下的剪辑矩形（visualRect）
         * - 修改点：为避免在极小缩放下片段过窄导致无法选中，
         *   在剪辑的命中测试时应用“最小命中宽度”保护：
         *   如果 clipRect.width() < minHitWidth，则围绕其中心点临时扩展命中矩形到 minHitWidth，
         *   仅用于contains判断，不影响绘制或布局的真实宽度。
         */
        if (point.y() < contentTop() || !model())
            return {};

        const int contentY = point.y() + verticalScrollBar()->value() - contentTop();
        if (contentY < 0)
            return {};
        // per-row 行高反查行号（2026-11-06 轨道展开：展开行更高，禁均分）
        const int row = static_cast<BaseTimeLineModel*>(model())->trackRowAt(contentY);
        if (row < 0 || row >= model()->rowCount())
            return {};

        const QModelIndex trackIndex = model()->index(row, 0);
        const QRect trackRect = visualRect(trackIndex);
        if (!trackRect.contains(point))
            return {};

        auto* track = static_cast<TrackData*>(trackIndex.internalPointer());
        const int minHitWidth = 15;
        const int contentX = point.x() + horizontalScrollBar()->value();
        // 2026-11-11 极限缩放加固：μs 域反算值必须 qint64 承载（缩到最小时
        // pointToFrame 可达 1.6e10 μs，int 截断 = 命中过滤窗口错乱）
        const qint64 frameLo = pointToFrame(qMax(0, contentX - minHitWidth)) - 1;
        const qint64 frameHi = pointToFrame(contentX) + 1;
        QList<int> clipRows;
        clipRowsInFrameRange(track, frameLo, frameHi, clipRows);

        for (int clipRow : clipRows) {
            const QModelIndex clipIndex = model()->index(clipRow, 0, trackIndex);
            QRect clipRect = visualRect(clipIndex);
            if (clipRect.width() < minHitWidth) {
                const int pad = minHitWidth - clipRect.width();
                clipRect.adjust(0, 0, pad, 0);
                clipRect = clipRect.intersected(trackRect);
            }
            if (clipRect.contains(point))
                return clipIndex;
        }
        return trackIndex;
    }

QRect BaseTimelineView::itemRect(const QModelIndex &index) const
{
    if (!index.isValid() || !model()) {
        return QRect();
    }
    auto* tlModel = static_cast<BaseTimeLineModel*>(model());
    // 获取轨道宽度
    int trackwidth = getTrackWdith()+ viewport()->width();
    if(index.parent()==QModelIndex())
        // 如果轨道索引
    {
        // 返回轨道矩形（2026-11-06 轨道展开：行高 per-row，展开行更高）
        return QRect(0, tlModel->trackRowY(index.row()) + contentTop(), trackwidth, tlModel->trackRowHeight(index.row()));
    }
     // 如果剪辑索引
    else{
        // 获取剪辑
        AbstractClipModel* clip = static_cast<AbstractClipModel*>(index.internalPointer());
        if (clip) {
            // 获取剪辑开始帧（2026-11-11 极限缩放加固：start/end 是 μs 域
            // qint64，int 承接截断——中转变量同域）
            const qint64 startFrame = clip->start();
            // 获取剪辑结束帧
            const qint64 endFrame = clip->end()+1;
            // 获取剪辑所在轨道行
            int trackRow = index.parent().row();
            // 获取剪辑开始点x
            int clipStartX = frameToPoint(startFrame);
            // 获取剪辑开始点y（trackRowY：展开行下方的行顶正确下移）
            int clipStartY = tlModel->trackRowY(trackRow) + contentTop();
            // 获取剪辑宽度
            int clipWidth = frameToPoint(endFrame - startFrame);
            // 获取剪辑所在轨道行开始点
            QPoint topLeft(clipStartX,clipStartY);
            // 返回剪辑矩形（clip 本体高度恒 trackHeight——展开附加区归 clip panel）
            return QRect(topLeft,QSize(clipWidth,trackHeight));
        }

    }
    return QRect();
}

int BaseTimelineView::getTrackWdith() const
{
    // 时间轴总时长是 μs（qint64）——旧 .toInt() 在 >35.8 分钟工程上溢出，
    // 滚动条 range 直接错乱（缩放焦点漂移的加重因素）
    const qint64 timelineLength =
        model()->data(QModelIndex(), TimelineRoles::TimelineLengthRole).toLongLong();
    if (timelineLength <= 0) {
        return viewport()->width();  // 如果没有片段，返回视口宽度
    }
    // 尾部余量（2026-11-16 用户反馈）：旧实现滚动到最右时最后一个片段的
    // 右缘贴死视口右缘，右缘拉伸线（±4px 命中带）一半压在视口外很难点中。
    // 内容宽追加固定 96px 尾余量——滚到最右时片段右缘距视口右缘恒 96 物理
    // 像素，任何缩放级别下都好点。余量随本函数对滚动条 range / 画布平移
    // clamp / wheelEvent 步长三处同步生效（同源天然一致）；itemRect 轨道
    // 底色亦随余量延伸，空白区不露底。缩放锚点钳制仍按内容 μs 域（语义：
    // 锚点在空白区缩放时内容末端保持锚点屏幕位置），不采样余量。
    return frameToPoint(timelineLength + 1) + 96;  // 基于时间轴长度的宽度（+1μs 防零宽）+ 尾余量
}

// 移动选定的剪辑
void BaseTimelineView::moveSelectedClip(qint64 dx, int dy, bool isMouse)
{
    QModelIndexList list = selectionModel()->selectedIndexes();
    if(list.isEmpty())
        return;
    // 【2026-11-18 μs 截断修复】μs 域 qint64——int 在 >35.8min 回绕
    //（同 1097 行鼠标路径已修的同族问题；本函数覆盖键盘方向键 + 跨轨拖拽）
    if (isMouse) {
        // 【2026-11-27 分组多选修正】绝对定位目标 = 被拖片段（m_dragIndex
        // 持久索引）——分组选中联动后 selectedIndexes 含全体组员，
        // list.first() 可能是任一组员，绝不能当拖拽片段用。组员平移由
        // handleMouseDrag 的分组联动负责，此处只动被拖片段。
        const QModelIndex dragIdx = m_dragIndex.isValid()
                                        ? QModelIndex(m_dragIndex)
                                        : list.first();
        getModel()->setData(dragIdx, std::max<qint64>(0, dx),
                            TimelineRoles::ClipPosRole);
        return;
    }
    // 键盘路径（2026-11-27 分组泛化）：全部选中片段各按 dx 微移（选中
    // 联动后 = 整组微移，REAPER 同语义）；逐片段钳 ≥0。
    for (const QModelIndex& idx : list) {
        if (!idx.parent().isValid())
            continue;
        const qint64 newPos = std::max<qint64>(
            0, idx.data(TimelineRoles::ClipInRole).toLongLong() + dx);
        // 更新模型数据
        // 非拖拽时 dataChanged 会局部刷新。
        getModel()->setData(idx, newPos, TimelineRoles::ClipPosRole);
    }
}

void BaseTimelineView::movePlayheadToFrame(qint64 us)
{
    // 直接设置时间码生成器的时刻位置（μs）。S_playheadMoved 会走局部刷新。
    getModel()->onSetPlayheadPos(us);
}

// ---- 片段分组（2026-11-27 用户定案：REAPER 式轻量关系语义）----------------

/// 点击选中片段后把同组成员一并选入（「分组内选中任意一个，另一个也
/// 自动选中」）。不在组 = 组员表空 = no-op。select(Select) 不动 currentIndex
///（current 保持被点的片段——属性面板/画布高亮语义不变，只是多选高亮）。
void BaseTimelineView::syncGroupSelection(const QModelIndex& clipIndex)
{
    if (!selectionModel() || !clipIndex.parent().isValid())
        return;
    auto* clip = static_cast<AbstractClipModel*>(clipIndex.internalPointer());
    if (!clip)
        return;
    const QStringList members = getModel()->groupMemberIdsOf(clip->clipAnchor());
    for (const QString& id : members) {
        const QModelIndex mi = getModel()->clipIndexById(id);
        if (mi.isValid() && mi != clipIndex)
            selectionModel()->select(mi, QItemSelectionModel::Select);
    }
}

/// Ctrl+G 切换（REAPER 语义）：收集当前选中的全部片段交给模型——
/// 均无组 → 合建新组；任一已组 → 全部从所属组摘出（解除）。
void BaseTimelineView::toggleGroupOnSelection()
{
    if (!selectionModel())
        return;
    QStringList ids;
    const QModelIndexList sel = selectionModel()->selectedIndexes();
    for (const QModelIndex& idx : sel) {
        if (!idx.parent().isValid())
            continue;
        if (auto* c = static_cast<AbstractClipModel*>(idx.internalPointer()))
            ids << c->clipAnchor();
    }
    if (ids.isEmpty())
        return;
    getModel()->toggleGroupOfClips(ids);
    scheduleRedraw(0);
}

/// 分组徽标（2026-11-27 用户定案终版）：组员片段左上角 res/icons/link.png
///（链条图标，组关系隐喻）。12×12 平滑缩放，垂直与标题文字墨迹对齐，
/// 水平贴左缘。
void BaseTimelineView::drawGroupBadge(QPainter* painter, const QRect& clipRect) const
{
    if (!painter)
        return;
    painter->save();
    // 【2026-11-27 用户定案】徽标 = res/icons/link.png（链条图标，组关系
    // 隐喻；32×32 缩至 12×12 平滑绘制）。垂直沿用文字墨迹对齐：标题
    // AlignCenter 行盒含 descent 空白，几何中心补偿上移 2px。
    static const QPixmap badge(QStringLiteral(":/icons/icons/link.png"));
    if (!badge.isNull()) {
        constexpr int kSide = 12;
        const int cy = clipRect.center().y() - 2;
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter->drawPixmap(QRect(clipRect.left() + 3, cy - kSide / 2, kSide, kSide),
                            badge);
    }
    painter->restore();
}

void BaseTimelineView::onUpdateViewport(){
    scheduleRedraw();
}

// 滚动视图
void BaseTimelineView::scheduleRedraw(int delayMs) {
    m_staticCacheDirty = true;
    if (!m_redrawCoalesceTimer) return;
    // 如果定时器已在等待中，无需重复启动；让多次请求自然合并
    if (!m_redrawCoalesceTimer->isActive()) {
        m_redrawCoalesceTimer->start(delayMs);
    }
}

void BaseTimelineView::performRedraw() {
    if (m_isRedrawing) return;
    m_isRedrawing = true;

    // P6（timeline-draw-zoom-review）：全量重绘前清空片段内容矩形缓存。
    // 该 map 只插不删曾是泄漏面：clip 销毁后键悬垂，指针地址复用时读到
    // 过期 QRect → updateClipGeometry 的脏区错算。全量重绘会经 drawTracks
    // 重建整个 map，此处清空零风险。
    m_clipContentRects.clear();

    // 内容变化才更新滚动条范围。时间轴没有持久编辑器。
    updateScrollBars();
    viewport()->update();

    m_isRedrawing = false;
}

void BaseTimelineView::onPlayheadMoved(qint64 us)
{
    const qint64 previous = m_paintedPlayheadUs;
    m_paintedPlayheadUs = us;
    if (!staticCacheReady()) {
        viewport()->update();
        return;
    }

    /**
     * U1（timeline-draw-zoom-review）：播放头跟随页翻。
     * 2026-11-16 电平触发改「边沿触发 + 视口主权」（对齐 Premiere/Resolve）。
     * 旧实现只要播放头持续在右缘外就每拍（~33ms）强制页翻——播放中拖滚动
     * 条回看、Ctrl+滚轮缩放的锚点定位都会在下一拍被拽回（缩放与游标抢视口）。
     * 新语义三规则：
     *  1) 页翻只在播放头「从视口内越到右缘外」的瞬间触发一次（边沿非电平）；
     *  2) scrollX 与上拍不同 = 用户动了视口（拖滚动条/滚轮/缩放锚点平移）
     *     → 该拍只刷新越界基线不跟随，此后视口归用户，直到下次真实越界
     *     或 seek（缩放把播放头"挤出"右缘属锚点数学结果，被本规则挡住）；
     *  3) seek 大跳变（位移 > 一整屏对应 μs）且新位置不在视口内 = 跟随
     *     接管，视口对齐播放头（跳时间码/循环回绕后回到播放头）。可见性
     *     判据必带：暂停时点击视口内标尺 jump 同样超一屏，对齐会把点击处
     *     从屏幕原位拽到左缘（视口无谓跳动）——只有目标不可见才接管。
     *     小步回退（jump < 一屏）不受扰。
     * 豁免保留：拖播放头（m_playheadSelected）/ 拖片段（m_interactiveDrag）
     * 不参与判定；缩放路径（setScaleAtPx/setScaleAt）零改动——scrollX 变化
     * 被规则 2 天然覆盖，无需各自重置基线。
     */
    if (!m_playheadSelected && !m_interactiveDrag && viewport() && us >= 0) {
        QScrollBar* hb = horizontalScrollBar();
        const int vw = viewport()->width();
        const int scrollNow = hb->value();
        const int headPx = frameToPoint(us);
        const int headX = headPx - scrollNow;
        const bool outsideRight = headX >= vw;              // 右缘外（规则 1 用）
        const bool inView = headX >= 0 && headX < vw;       // 可见（规则 3 用）
        const qint64 jump = (previous >= 0) ? qAbs(us - previous) : 0;
        const double ts = m_timescale;
        const qint64 viewportUs = (ts > 0.0)
            ? static_cast<qint64>(vw / ts) : 0;

        if (scrollNow != m_lastFollowScrollX) {
            // 规则 2：用户动了视口——只刷新基线，本拍不跟随
            m_playheadOutside = outsideRight;
        } else if (jump > viewportUs && !inView) {
            // 规则 3：seek 大跳变且新位置不可见——跟随接管（clamp 兜底）
            hb->setValue(qBound(hb->minimum(), headPx, hb->maximum()));
            m_playheadOutside = false;
        } else if (outsideRight && !m_playheadOutside) {
            // 规则 1：边沿越界——页翻一次（播放头贴左缘）
            hb->setValue(qBound(hb->minimum(), headPx, hb->maximum()));
            m_playheadOutside = false;
        } else {
            m_playheadOutside = outsideRight;
        }
        m_lastFollowScrollX = hb->value(); // 记录页翻/对齐后的实际位置
    }

    if (previous >= 0 && previous != us)
        viewport()->update(playheadDirtyRect(previous));
    viewport()->update(playheadDirtyRect(us));
}

bool BaseTimelineView::staticCacheReady() const
{
    if (m_staticCacheDirty || m_staticCache.isNull() || !viewport())
        return false;
    const qreal dpr = viewport()->devicePixelRatio();
    const QSize px(qRound(viewport()->width() * dpr), qRound(viewport()->height() * dpr));
    return m_staticCache.size() == px;
}

QRect BaseTimelineView::playheadDirtyRect(qint64 us) const
{
    if (us < 0 || !viewport())
        return {};
    const int x = frameToPoint(us) - horizontalScrollBar()->value();
    const int pad = playheadwidth + 2;
    const int top = qMax(0, contentTop() - playheadheight);
    return QRect(x - pad, top, pad * 2 + 1, viewport()->height() - top).intersected(viewport()->rect());
}

void BaseTimelineView::ensureStaticCache()
{
    QWidget* vp = viewport();
    if (!vp || vp->width() <= 0 || vp->height() <= 0)
        return;
    if (staticCacheReady())
        return;
    if (m_interactiveDrag && Model)
        Model->syncInteractiveClipOrder();

    const qreal dpr = vp->devicePixelRatio();
    m_staticCache = QPixmap(qRound(vp->width() * dpr), qRound(vp->height() * dpr));
    m_staticCache.setDevicePixelRatio(dpr);
    m_staticCache.fill(m_timelineBgColor);

    QPainter cachePainter(&m_staticCache);
    const QRect rect(0, 0, vp->width(), vp->height());
    drawStaticLayers(&cachePainter, rect);
    m_staticCacheDirty = false;
}

QRect BaseTimelineView::clipContentBounds(AbstractClipModel* clip, int trackRow) const
{
    if (!clip || !model())
        return {};
    const int x = frameToPoint(clip->start());
    const int width = qMax(1, frameToPoint(clip->end() - clip->start() + 1));
    // 2026-11-06 轨道展开：行顶 y 走模型前缀和（展开行下移）；clip 本体高度仍 trackHeight
    const int y = static_cast<const BaseTimeLineModel*>(model())->trackRowY(trackRow) + contentTop();
    // 右侧多留一截，盖住画在片段矩形外面的标题（旧 Trigger 文字条右扩
    // 40 → +44；2026-11-25 Control L 形角标横条按文本宽度延伸上限 120
    // → +124。外溢超界 = 部分重绘残留旧像素——选中补绘出现亮色残段/文字
    // 叠加伪影，边距必须 ≥ 全部片段绘制的最大右溢）。
    return QRect(x, y, width, trackHeight).adjusted(-4, -4, 124, 4);
}

void BaseTimelineView::updateClipGeometry(const QModelIndex& index)
{
    if (!index.isValid() || !index.parent().isValid() || !viewport())
        return;
    auto* clip = static_cast<AbstractClipModel*>(index.internalPointer());
    if (!clip)
        return;
    if (!staticCacheReady()) {
        scheduleRedraw();
        return;
    }

    const QRect now = clipContentBounds(clip, index.parent().row());
    const auto found = m_clipContentRects.find(clip);
    const QRect old = found == m_clipContentRects.end() ? now : found->second;
    m_clipContentRects[clip] = now;

    // P7：走 scrollOffset() 统一读点（滚动条真值缓存）
    const QPoint scroll = scrollOffset();
    QRegion dirty(old.translated(-scroll));
    dirty += now.translated(-scroll);
    dirty &= viewport()->rect();
    if (dirty.isEmpty())
        return;
    repaintStaticCache(dirty);
    viewport()->update(dirty.boundingRect());
}

void BaseTimelineView::syncScrollOffsetFromScrollBars()
{
    /**
     * @brief 从滚动条同步 m_scrollOffset
     * @details
     * 滚动条（horizontalScrollBar/verticalScrollBar）是 QAbstractItemView 的内建滚动状态。
     * 当前项目历史代码同时维护了 m_scrollOffset，因此必须在滚动发生后同步缓存，保证绘制/命中测试一致。
     */
    m_scrollOffset = QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
}

void BaseTimelineView::setScrollOffsetClamped(const QPoint& offset)
{
    /**
     * @brief 设置滚动偏移并同步滚动条（自动夹紧）
     * @details
     * 禁止直接修改 m_scrollOffset；正确做法是设置滚动条 value，让 QAbstractItemView 走标准滚动路径。
     * 这里做夹紧，避免出现负值或超过 maximum 的情况。
     */
    const int x = qBound(horizontalScrollBar()->minimum(), offset.x(), horizontalScrollBar()->maximum());
    const int y = qBound(verticalScrollBar()->minimum(),   offset.y(), verticalScrollBar()->maximum());

    horizontalScrollBar()->setValue(x);
    verticalScrollBar()->setValue(y);

    syncScrollOffsetFromScrollBars();
}

// 更新滚动条
void BaseTimelineView::updateScrollBars()
{
    /**
     * @brief 更新滚动条范围（与 TrackListView 使用相同几何口径）
     * @details
     * 以滚动条为唯一真值来源：
     * - 垂直内容总高度 = contentTop(标尺+工具栏) + Σ 各行高
     *   （2026-11-06 轨道展开：展开行 = trackHeight + 附加高度）
     * - 两个视图必须使用同一公式（模型 trackRowHeight 前缀和），否则会出现滚动不同步、行对不齐
     */
    if (!model())
        return;

    const int maxX = qMax(0, getTrackWdith() - viewport()->width());
    horizontalScrollBar()->setRange(0, maxX);

    const int contentTop = rulerHeight + toolbarHeight;
    // 2026-11-06 轨道展开：总高 = Σ 各行高（展开行 = trackHeight + 附加高度）
    const int totalHeight = static_cast<BaseTimeLineModel*>(model())->totalTracksHeight() + contentTop;
    const int maxY = qMax(0, totalHeight - viewport()->height());
    verticalScrollBar()->setRange(0, maxY);

    // range 变化可能导致 value 被 Qt 自动夹紧，这里同步一次缓存
    syncScrollOffsetFromScrollBars();
}

bool BaseTimelineView::edit(const QModelIndex &index, EditTrigger trigger, QEvent *event)
{
    // 轨道名在左侧列表里双击编辑。时间轴上选中轨道时不要弹出输入框。
    if (!index.parent().isValid())
        return false;
    return QAbstractItemView::edit(index, trigger, event);
}

void BaseTimelineView::scrollContentsBy(int dx, int dy)
{
    /**
     * @brief 滚动条变化后的视口滚动
     * @details
     * dx/dy 是内容相对视口的位移：滚动条增大时为负，已有像素向左/上移动。
     * 缓存能平移时只重画新露出的条带；缩放、改内容或跨度超过视口时整页重建。
     */
    QAbstractItemView::scrollContentsBy(dx, dy);
    syncScrollOffsetFromScrollBars();
    if (dx == 0 && dy == 0)
        return;
    if (!shiftStaticCache(dx, dy))
        m_staticCacheDirty = true;
    if (viewport())
        viewport()->update();
}

bool BaseTimelineView::shiftStaticCache(int dx, int dy)
{
    QWidget* vp = viewport();
    if (!vp || !staticCacheReady())
        return false;

    const int w = vp->width();
    const int h = vp->height();
    if (w <= 0 || h <= 0)
        return false;
    // 一次跨过整个视口时，平移省不下绘制。
    if (qAbs(dx) >= w || qAbs(dy) >= h)
        return false;

    const int header = qBound(0, contentTop(), h);
    // 刻度横线画在 contentTop() 这一像素上。裁切高度若正好是 contentTop()，
    // 这一行会落进轨道区域，上下滚动时被轨道背景盖住。
    const int rulerBottom = qMin(h, header + 1);

    /**
     * P1（timeline-draw-zoom-review）：QPixmap::scroll 原地平移替代
     * "新 QPixmap 分配 + fill + 整图 blit"。原实现每次滚动都整图拷贝两遍
     * （一次分配 + 两次全尺寸 drawPixmap），滚动是最高频路径，这里是
     * 最大单点开销。scroll(dx,dy,rect) 只搬运裁剪矩形内的像素，标尺区
     * 只跟横向滚动、轨道区横竖都跟，语义与原 drawPixmap(dx[,dy]) 完全
     * 一致；平移后暴露出的像素未定义，由下方 exposed 补绘兜住。
     */
    if (rulerBottom > 0)
        m_staticCache.scroll(dx, 0, QRect(0, 0, w, rulerBottom));
    if (rulerBottom < h)
        m_staticCache.scroll(dx, dy, QRect(0, rulerBottom, w, h - rulerBottom));

    // 多画 1 像素，盖住条带接缝上的刻度线。
    QRegion exposed;
    if (dx > 0)
        exposed += QRect(0, 0, qMin(w, dx + 1), h);
    else if (dx < 0)
        exposed += QRect(qMax(0, w + dx - 1), 0, qMin(w, -dx + 1), h);
    if (dy != 0 && rulerBottom < h) {
        const int contentH = h - rulerBottom;
        const int band = qMin(contentH, qAbs(dy) + 1);
        if (dy > 0)
            exposed += QRect(0, rulerBottom, w, band);
        else
            exposed += QRect(0, h - band, w, band);
        // 轨道条带的重绘会铺背景。标尺整段再画一次，底边横线才不会被盖住。
        exposed += QRect(0, 0, w, rulerBottom);
    }
    repaintStaticCache(exposed);
    return true;
}

void BaseTimelineView::repaintStaticCache(const QRegion& region)
{
    if (region.isEmpty() || m_staticCache.isNull() || !viewport())
        return;
    QPainter painter(&m_staticCache);
    painter.setClipRegion(region);
    const QRect rect(0, 0, viewport()->width(), viewport()->height());
    drawStaticLayers(&painter, rect);
}

void BaseTimelineView::drawStaticLayers(QPainter* painter, const QRect& rect)
{
    drawBackground(painter, rect);
    drawVerticalTimeLines(painter, rect);
    drawTracks(painter);
    drawTimeRuler(painter, rect);
}

qint64 BaseTimelineView::pointToFrame(int point) const
{
    /**
     * 将像素位置转换为时刻（μs；使用实例级 m_timescale，避免跨窗口干扰）
     * - 2026-11-10 微秒原生：m_timescale 语义 = 像素/μs
     * - 当 m_timescale 越小，表示更"缩小"，则每个像素代表更长时间
     * - 2026-11-11 极限缩放加固：timescale ≤ 0（异常态）除零=整数转换 UB
     *   ——正常流程 minTimescale(1e-5) > 0 不会触发，防御性兜底返回 0
     */
    if (m_timescale <= 0.0)
        return 0;
    return qRound64(static_cast<double>(point) / m_timescale);
}

int BaseTimelineView::frameToPoint(qint64 frame) const
{
    /**
     * 将时刻（μs）转换为像素坐标（使用实例级 m_timescale，避免跨窗口干扰）
     * - 当 m_timescale 越小，表示更"缩小"，则单位时间占据更少像素
     * - 2026-11-11 极限缩放加固：同 pointToFrame，防御异常态除零
     */
    if (m_timescale <= 0.0)
        return 0;
    return qRound(static_cast<double>(frame) * m_timescale);
}

void BaseTimelineView::contextMenuEvent(QContextMenuEvent* event) {
    // 构建并弹出右键菜单（统一一个 QMenu 实例）
    // 【2026-11-16 用户拍板】"Focus cursor"（滚动视图到播放头）菜单项及
    // 其功能移除——空白区右键零项时不再弹空菜单（exec 前 isEmpty 守卫）。
    QModelIndex index = indexAt(event->pos());
    QMenu contextMenu(this);

    // 【标记点 2026-12-07】标尺区右键：打点/跳转/删点（不与片段菜单混——
    // 标尺无片段索引，命中判定 = y 在标尺条带内）
    if (event->pos().y() <= rulerHeight + toolbarHeight) {
        const RulerMarker hit = rulerMarkerAt(event->pos());
        if (!hit.id.isEmpty()) {
            QAction* goAct = contextMenu.addAction(
                tr("跳转到标记 %1").arg(hit.name));
            connect(goAct, &QAction::triggered, this,
                    [this, us = hit.timeUs]() { movePlayheadToFrame(us); });
            QAction* delAct = contextMenu.addAction(
                tr("删除标记 %1").arg(hit.name));
            delAct->setIcon(QIcon(":/icons/icons/trash.png"));
            connect(delAct, &QAction::triggered, this, [this, id = hit.id]() {
                getModel()->removeMarker(id);
                viewport()->update();
            });
        } else {
            QAction* addAct = contextMenu.addAction(tr("在此添加标记"));
            addAct->setIcon(QIcon(":/icons/icons/add.png"));
            connect(addAct, &QAction::triggered, this,
                    [this, us = pointToFrame(event->pos().x() +
                                             m_scrollOffset.x())]() {
                getModel()->addMarker(us);
                viewport()->update();
            });
        }
        if (!contextMenu.isEmpty())
            contextMenu.exec(event->globalPos());
        QAbstractItemView::contextMenuEvent(event);
        return;
    }

    // 如果点击在轨道（无父）上，添加"Add Item"子菜单。【2026-11-15 轨道
    // 去类型化】片段类型不再由轨道决定——子菜单列出插件类型表，用户显式
    // 选择要创建的片段类型（onAddClip 的 type 参数）。【2026-12-07 三级
    // 目录】类型平铺（9+ 项）过长——按插件声明的 clipCategory() 归组建
    // 二级子菜单（右键 → 添加片段 → 分类 → 类型）。
    if (index.isValid() && !index.parent().isValid()) {
        QMenu* addItemMenu = contextMenu.addMenu(tr("添加片段"));
        addItemMenu->setIcon(QIcon(":/icons/icons/add.png"));
        const int trackIndex = index.row();
        const qint64 startFrame =
            pointToFrame(event->pos().x() + m_scrollOffset.x());
        const QStringList itemTypes =
            getModel()->getPluginLoader()
                ? getModel()->getPluginLoader()->getAvailableTypes()
                : QStringList();
        if (itemTypes.isEmpty()) {
            QAction* disabled = addItemMenu->addAction(tr("（无可用片段插件）"));
            disabled->setEnabled(false);
        }

        // 分类归组：分类串 = 插件侧 clipCategory() 翻译后的显示名，同
        // (context, source) 词条保证同分类各插件返回串一致才归并进同一
        // 子菜单；未声明分类的类型统一落「其他」兜底组排尾（新插件零宿主
        // 改动、不丢创建入口——类型知识跟片段走，同 P2-B 原则）。
        const auto addTypeAction = [this, trackIndex, startFrame](QMenu* menu,
                                                                  const QString& type) {
            QAction* addItemAction = menu->addAction(tr("添加 %1 片段").arg(type));
            connect(addItemAction, &QAction::triggered, [this, trackIndex, startFrame, type]() {
                getModel()->onAddClip(trackIndex, startFrame, type);
            });
        };
        QMap<QString, QStringList> grouped; // 已声明分类 → 类型串（QMap 迭代 = 按分类名排序）
        QStringList uncategorized;          // 未声明分类（兜底组排尾）
        for (const QString& type : itemTypes) {
            ClipPlugInterface* plugin =
                getModel()->getPluginLoader()
                    ? getModel()->getPluginLoader()->getPluginByType(type)
                    : nullptr;
            const QString category = plugin ? plugin->clipCategory() : QString();
            if (category.isEmpty())
                uncategorized.append(type);
            else
                grouped[category].append(type);
        }
        for (auto it = grouped.constBegin(); it != grouped.constEnd(); ++it) {
            QMenu* categoryMenu = addItemMenu->addMenu(it.key());
            for (const QString& type : it.value())
                addTypeAction(categoryMenu, type);
        }
        if (!uncategorized.isEmpty()) {
            QMenu* otherMenu = addItemMenu->addMenu(tr("其他"));
            for (const QString& type : uncategorized)
                addTypeAction(otherMenu, type);
        }
    }

    // 如果点击在已选中的剪辑上，添加“Delete Clip”
    if (index.isValid() && selectionModel()->isSelected(index)) {
        // ---- 关键帧右键菜单（2026-11-05 曲线编辑带；2026-11-09 合并关键帧
        // 模式重开交互）——右键点中关键帧时优先询问模型自定义菜单（合并
        // 模式的"删除该帧全部/按参数删除"两级语义），模型未提供时回退
        // 默认 Delete Keyframe 单项（通用兜底）。片段级删除仍可通过先点
        // 选片段标题区再右键到达。
        if (index.parent().isValid()) {
            auto* kfClip = static_cast<AbstractClipModel*>(index.internalPointer());
            const QRect kfClipRect = visualRect(index).adjusted(0, clipoffset, 0, -clipoffset);
            const AbstractClipModel::KeyframeHit kf =
                kfClip ? kfClip->hitKeyframe(event->pos() - kfClipRect.topLeft(), kfClipRect)
                       : AbstractClipModel::KeyframeHit{};
            if (kf.hit && kfClip) {
                const bool custom =
                    kfClip->appendKeyframeContextMenu(contextMenu, kf);
                if (!custom) {
                    QAction* deleteKeyAction = new QAction(tr("删除关键帧"), this);
                    deleteKeyAction->setIcon(QIcon(":/icons/icons/trash.png"));
                    // 【悬垂防御】菜单 exec 是模态事件循环——期间片段可能被
                    // 其他路径删除，QModelIndex 会失效；持久索引在行删除后
                    // 自动无效，触发时 hitKeyframe 所指对象已析构则短路。
                    connect(deleteKeyAction, &QAction::triggered,
                            [this, idx = QPersistentModelIndex(index), kfClip, kf]() {
                        if (!idx.isValid()) return;
                        if (kfClip->removeKeyframe(kf.channel, kf.key)) {
                            updateClipGeometry(idx); // 局部重绘（键/曲线消失）
                        }
                    });
                    contextMenu.addAction(deleteKeyAction);
                }
            }
        }
        QAction* deleteClipAction = new QAction(tr("删除片段"), this);
        deleteClipAction->setIcon(QIcon(":/icons/icons/trash.png"));
        // 【悬垂防御】同上：模态菜单期间行可能被删——持久索引失效即短路
        //（onDeleteClip 内部另有行号越界双重防御）。
        connect(deleteClipAction, &QAction::triggered,
                [this, idx = QPersistentModelIndex(index)]() {
            if (!idx.isValid()) return;
            getModel()->onDeleteClip(idx);
            selectionModel()->clearSelection();
            viewport()->update();
        });
        contextMenu.addAction(deleteClipAction);
    }

    // 统一显示菜单（空菜单不弹——右键空白区（轨道外/无项）静默忽略）
    if (!contextMenu.isEmpty())
        contextMenu.exec(event->globalPos());

    // 调用基类处理（保持与原逻辑一致）
    QAbstractItemView::contextMenuEvent(event);
}

void BaseTimelineView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::RightButton) {
        // 处理左键按下的情况
        QAbstractItemView::mouseReleaseEvent(event);
        return;
    }

    // 【标记点 2026-12-07】旗标点击/拖拽收尾：未拖 = 跳转到标记时刻
    //（点击语义）；拖过 = 已由 move 完成移位，此处仅清态。
    if (!m_markerDragId.isEmpty()) {
        if (!m_markerDragMoved) {
            for (const auto& mk : getModel()->markers())
                if (mk.id == m_markerDragId) {
                    movePlayheadToFrame(mk.timeUs);
                    break;
                }
        }
        m_markerDragId.clear();
        m_markerDragMoved = false;
    }

    finishClipDrag();
    finishKeyframeDrag(); // 关键帧拖拽收尾（未处于拖拽时为 no-op）

    // 结束画布平移模式
    

        m_isPanning = false;
        // m_panMoved = false;
  

    mouseHeld = false;
    m_playheadSelected = false;
    // U4：播放头拖拽结束，停掉可能仍在跑的边缘自动横滚定时器
    //（tick 的兜底停止条件已不匹配 m_playheadSelected，这里主动收）
    if (m_edgeScrollTimer && m_edgeScrollTimer->isActive()) {
        m_edgeScrollDir = 0;
        m_edgeScrollTimer->stop();
    }
    m_mouseEnd = event->pos();
    updateCursorShape();
    //pressed outside of selection
    QAbstractItemView::mouseReleaseEvent(event);
}

void BaseTimelineView::mouseDoubleClickEvent(QMouseEvent *event)
{
    QModelIndex index = indexAt(event->pos());
    // 创建并显示属性对话框
    showClipProperty(index);
    QAbstractItemView::mouseDoubleClickEvent(event);
}

void BaseTimelineView::leaveEvent(QEvent *event)
{
    finishClipDrag();
    finishKeyframeDrag(); // 拖拽中鼠标离开视口：同样清态（光标随 updateCursorShape 恢复）
    mouseHeld = false;
    // 【播放头拖拽残留 2026-11-20】标尺拖播放头中鼠标离窗（未 grabMouse，
    // 松开事件收不到），回窗后 mouseMove 会以"未按下"状态继续拽播放头
    //——离窗即收拖拽态，与 mouseHeld/拖拽状态同批清理。
    m_playheadSelected = false;
    m_isPanning = false;
    // 【标记点 2026-12-07】旗标 pending/拖拽态随离窗一并清理
    m_markerDragId.clear();
    m_markerDragMoved = false;
    // selectionModel()->clear();
    m_hoverIndex = QModelIndex();
    QAbstractItemView::leaveEvent(event);
}

// 设置缩放比例（锚点=播放头）
void BaseTimelineView::setScale(double value)
{
    /**
     * 兼容入口：以播放头为锚点缩放（滑条等既有调用方语义不变）。
     */
    if (getModel())
        setScaleAt(value, getModel()->getPlayheadPos());
    else
        setScaleAt(value, 0);
}

void BaseTimelineView::setScaleAt(double value, qint64 anchorUs)
{
    /**
     * 根据归一化比例更新本视图实例的时间刻度（像素/μs），并保持锚点时刻
     * 在视口中的像素位置不变（2026-11-10 缩放焦点修复）。
     *
     * 旧实现三个缺陷：
     * 1. 改完 m_timescale 后未先 updateScrollBars 就 setScrollOffsetClamped
     *    ——夹紧用的是旧 timescale 口径的 maximum，放大时焦点修正量被错误
     *    夹掉（焦点漂移），且缩放后滚动条 range 不刷新（放大滚不到右侧、
     *    缩小滚进空白）；
     * 2. 焦点恒为播放头——播放头不在视口内时，缩放导致视口内容大幅平移，
     *   体感"画面乱跳"；Ctrl+滚轮应以鼠标位置为锚（主流时间轴语义）；
     * 3. 焦点像素计算每步重复 round，锚点式表达更直接：
     *    scrollNew = anchorUs*newTs - (anchorUs*oldTs - scrollOld)。
     */
    // 1. 旧刻度保存 + 输入钳制 + 无变化短路（避免同值重算引发闪烁）
    const double oldTimescale = m_timescale;
    const double ratio = qBound(0.0, value, 1.0);
    // 2026-11-16 缩放映射改对数：timescale = minTs × (baseTs/minTs)^ratio。
    // 线性映射跨 2.5 个数量级，低端每步缩放被 minTs 垫底稀释成亚像素
    //（乘法 0.9^n 渐近 0 永不到达）——缩到最小附近后回滚要爬百余步
    //（用户报"回滚长时间不动"）。对数映射每步视觉变化恒定，钳制 [0,1]
    // 即朴素两端限制，无死区。
    const double newTimescale = m_minTimescale
        * qPow(static_cast<double>(m_baseTimeScale) / m_minTimescale, ratio);
    if (newTimescale == oldTimescale)
        return;
    m_timescale = newTimescale;

    // 1.5 锚点钳制到内容域（2026-11-10 滚动体感修复）：
    //     锚点在空白区/内容外时（鼠标停在右缘空白反复缩放），锚点时刻恒
    //     保持屏幕位置 → 内容被持续推离视口（"很容易就把片段缩放到视口
    //     之外"）。钳到 [0, 内容末端] 后，内容末端保持在鼠标下，缩放再
    //     激进内容也至少部分可见。
    if (model()) {
        const qint64 contentUs =
            model()->data(QModelIndex(), TimelineRoles::TimelineLengthRole)
                .toLongLong();
        if (contentUs > 0)
            anchorUs = qBound<qint64>(0, anchorUs, contentUs);
    }

    // 2. 锚点保持：目标滚动偏移 = 锚点新像素位置 - 锚点旧视口内偏移
    //    （先算好目标，再更新 range——缩小场景 Qt 会在 setRange 时自动夹紧
    //    value 并同步 m_scrollOffset，不能在 updateScrollBars 之后再用缓存值）
    const int anchorPxOld = qRound(static_cast<double>(anchorUs) * oldTimescale);
    const int anchorPxNew = qRound(static_cast<double>(anchorUs) * m_timescale);
    const int targetX = qMax(0, anchorPxNew - (anchorPxOld - m_scrollOffset.x()));

    // 3. 刻度已变，旧缓存不能按像素平移；缩放属于大变化，整页重建
    m_staticCacheDirty = true;
    currentScale = ratio;
    // P6：缩放改变所有片段的像素几何，内容矩形缓存整体失效
    m_clipContentRects.clear();

    // 4. 先按新口径刷新滚动条 range，再显式设置目标偏移（夹紧按新 range 进行）
    updateScrollBars();
    setScrollOffsetClamped(QPoint(targetX, m_scrollOffset.y()));

    // 5. 更新界面
    scheduleRedraw();
}

void BaseTimelineView::setScaleAtPx(double value, int anchorViewportX)
{
    /**
     * U6（timeline-draw-zoom-review）：像素锚点缩放。
     * 锚点内容像素（浮点，不取整）= anchorViewportX + scrollOld；
     * 保持锚点在视口中的像素位置不动 →
     *   targetScroll = anchorContentPx × newTs/oldTs − anchorViewportX
     * 与 setScaleAt 的 μs 锚公式同构，但消掉 pointToFrame(qRound64) 与
     * anchorUs×ts(qRound) 两层取整——连续缩放每步 ±0.5px 随机蠕动消除。
     */
    const double oldTs = m_timescale;
    const double ratio = qBound(0.0, value, 1.0);
    // 2026-11-16 缩放映射改对数（与 setScaleAt 同式）：每步视觉变化恒定，
    // 线性映射的低端死区（回滚爬行）消除，钳制 [0,1] 即两端限制。
    const double newTs = m_minTimescale
        * qPow(static_cast<double>(m_baseTimeScale) / m_minTimescale, ratio);
    if (newTs == oldTs)
        return;

    // 锚点内容像素钳到内容域（与 setScaleAt 的 μs 域钳制同语义：
    // 锚点在空白区反复缩放时内容末端保持在锚点屏幕位置）
    double anchorContentPx =
        static_cast<double>(anchorViewportX) + m_scrollOffset.x();
    if (model()) {
        const qint64 contentUs = model()->data(
            QModelIndex(), TimelineRoles::TimelineLengthRole).toLongLong();
        if (contentUs > 0)
            anchorContentPx = qBound(0.0, anchorContentPx, contentUs * oldTs);
    }

    m_timescale = newTs;

    const double targetXd = anchorContentPx * (newTs / oldTs) - anchorViewportX;

    m_staticCacheDirty = true;
    currentScale = ratio;
    // 注意：此处不同步 m_zoomTarget——本函数只被滚轮路径调用（wheelEvent
    // 直通 / P5 合并回调），调用方已把过冲累积在 m_zoomTarget 里，同步会把
    // 过冲抹掉导致边界死锁回归。外部显式设置走 setScaleAt（那里同步）。
    m_clipContentRects.clear(); // P6：缩放改变所有片段像素几何

    updateScrollBars();
    setScrollOffsetClamped(QPoint(
        qMax(0, static_cast<int>(std::lround(targetXd))), m_scrollOffset.y()));

    scheduleRedraw();
}

void BaseTimelineView::updateEdgeScrollDir()
{
    /**
     * U5（timeline-draw-zoom-review）：边缘横滚深度分档——越缘越深滚越快。
     * 缘带 48px 内按"距被压缘的深度"分三档：内带 <16px = 36px/tick、
     * 中带 16~32 = 24、外带 32~48 = 12（旧实现恒速 24）。步长直接并入
     * m_edgeScrollDir（带符号 px/tick），tick 逻辑不变；启停仍在
     * handleMouseDrag 事件流内判定——合成事件不进事件循环 → 零干扰契约保持。
     */
    const int edge = 48;
    const int vw = viewport()->width();
    const int mx = m_mouseEnd.x();
    int step = 0;
    if (mx < edge) {
        const int d = qMax(0, mx); // 距左缘深度（鼠标出界 = 压边）
        step = (d < 16) ? 36 : (d < 32 ? 24 : 12);
        m_edgeScrollDir = -step;
    } else if (mx > vw - edge) {
        const int d = qMax(0, vw - mx);
        step = (d < 16) ? 36 : (d < 32 ? 24 : 12);
        m_edgeScrollDir = step;
    } else if (m_edgeScrollDir != 0) {
        m_edgeScrollDir = 0; // 离缘即停（定时器 tick 兜底 stop）
        m_edgeScrollTimer->stop();
        return;
    }
    if (step != 0 && !m_edgeScrollTimer->isActive())
        m_edgeScrollTimer->start();
}

void BaseTimelineView::resizeEvent(QResizeEvent *event)
{
    scheduleRedraw();
    QAbstractItemView::resizeEvent(event);
}

void BaseTimelineView::rowsAboutToBeRemoved(const QModelIndex& parent, int start, int end)
{
    /**
     * P6（timeline-draw-zoom-review）：行删除（片段或整条轨道）前清空
     * 内容矩形缓存。m_clipContentRects 的键是裸 AbstractClipModel*，行删除
     * 后这些对象随之销毁，残留条目=悬垂键；指针地址被新 clip 复用时，
     * updateClipGeometry 会读到过期的 QRect 造成脏区错算/伪影。
     * 基类处理后走全量重绘路径重建缓存。
     */
    Q_UNUSED(parent);
    Q_UNUSED(start);
    Q_UNUSED(end);
    m_clipContentRects.clear();
    QAbstractItemView::rowsAboutToBeRemoved(parent, start, end);
}

void BaseTimelineView::showEvent(QShowEvent *event)
{
    /**
     * @brief 显示事件
     * @details
     * 兜底逻辑：
     * - 如果外部没有注入共享 selectionModel，则创建一个本地 selectionModel。
     * - 如果本视图未被 Controller 托管（独立使用），则在此处按需绑定“模型变化 -> 合并重绘”。
     */
    if (!selectionModel() && model()) {
        setSelectionModel(new QItemSelectionModel(model(), this));
    }

    // 独立使用场景：没有 Controller 时，视图需要自己监听模型变化来刷新
    if (!property("qtimeline_managed").toBool() && !property("qtimeline_model_bound").toBool() && Model) {
        // 结构变化（增删/移动/重置）才全量重建；片段级 dataChanged 走
        // updateClipGeometry 脏区补绘（与托管路径 BaseTimeLineWidget 同款）。
        // 【2026-11-15 性能修复】此前 dataChanged 一律 scheduleRedraw 全页
        // 重建——片段属性/备注/关键帧镜像/几何每次变更都整页重画，令 P7
        // 脏区路径形同虚设。轨道行 dataChanged（名称等）不参与本视图绘制
        //（轨道名只在左侧列表），忽略。
        connect(Model, &QAbstractItemModel::modelReset,   this, [this]() { scheduleRedraw(); });
        connect(Model, &QAbstractItemModel::rowsInserted, this, [this]() { scheduleRedraw(); });
        connect(Model, &QAbstractItemModel::rowsRemoved,  this, [this]() { scheduleRedraw(); });
        connect(Model, &QAbstractItemModel::rowsMoved,    this, [this]() { scheduleRedraw(); });
        connect(Model, &QAbstractItemModel::dataChanged,  this,
                [this](const QModelIndex& topLeft, const QModelIndex& bottomRight) {
            if (!topLeft.parent().isValid())
                return; // 轨道行数据：时间轴视图零消费
            for (int row = topLeft.row(); row <= bottomRight.row(); ++row)
                updateClipGeometry(topLeft.sibling(row, topLeft.column()));
        });

        connect(Model, &BaseTimeLineModel::S_playheadMoved, this, [this](qint64 us) { onPlayheadMoved(us); });
        // 长度变化只影响滚动范围（缓存按视口尺寸驻留，网格/标尺不依赖长度）
        // ——更新滚动条即可，无需全页重建。【2026-11-15】此前 scheduleRedraw
        // 使拖拽延长时间线的每一拍都整页重画。
        connect(Model, &BaseTimeLineModel::S_LengthChanged, this, [this](qint64) { updateScrollBars(); });

        setProperty("qtimeline_model_bound", true);
    }

    updateScrollBars();
    QAbstractItemView::showEvent(event);
}

void BaseTimelineView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::RightButton) {
        QAbstractItemView::mousePressEvent(event);
        return;
    }

    m_mouseStart = event->pos();
    m_mouseEnd = event->pos();
    mouseHeld = true;

    // 清除当前选择（selectionModel 可能由外部注入；兜底情况也可能尚未创建）
    // 【2026-11-20 单片段选中卡死修复】clearSelection 只清高亮、不动
    // currentIndex（不发 currentChanged）——跨组件同步（画布高亮/属性
    // 面板）只挂 currentChanged，会整体残留旧片段选中。显式清 current
    //（Current flag 只换 current 不碰 selection）：每次按下必发
    // currentChanged，"取消→重选同一片段"链路贯通（多片段时靠
    // "选另一个"天然自愈，单片段场景为唯一路径——BUG 恰在此显形）。
    // 【2026-11-27 分组配套多选】Ctrl+点片段 = 增删选区（REAPER 同款
    // 手势）——保留现有选择不做按下清空；其余路径维持上述原语义。
    QModelIndex item = indexAt(event->pos());
    const bool ctrlOnClip =
        (event->modifiers() & Qt::ControlModifier) &&
        item.isValid() && item.parent().isValid();
    if (!ctrlOnClip && selectionModel()) {
        // 【2026-11-27 顺序对调·选中残留修复】先清 current、后清 selection：
        // clearSelection 同步触发 selectionChanged，若此刻 current 未清，
        // 槽内脏区补绘仍把旧片段当 selectedClip 画加深（点击空白取消选中后
        // 加深残留）。先清 current 让补绘看到空状态。
        selectionModel()->setCurrentIndex(QModelIndex(),
                                          QItemSelectionModel::Current);
        selectionModel()->clearSelection();
    }

    //鼠标点击位置在标尺上就移动播放头
    if (m_mouseStart.y() <= rulerHeight + toolbarHeight)
    {
        // 【2026-12-07 标记点】先判标记旗标命中：左键点击 = 播放头跳转
        // 该时刻；按住拖动 = 移位标记（release 侧按拖拽阈值区分收尾）——
        // 命中区仅旗标 ±6px，标尺其余区域 scrub 手势不变。
        const RulerMarker hitMarker = rulerMarkerAt(event->pos());
        if (!hitMarker.id.isEmpty()) {
            m_markerDragId    = hitMarker.id;
            m_markerDragStart = event->pos();
            m_markerDragMoved = false;
            m_playheadSelected = false;
            viewport()->update();
            return;
        }
        m_playheadSelected = true;
        return;
    }
    //如果点击在轨道上的的空白处
    //【2026-11-06 用户定案】内容区点击/拖拽不再移动播放头——播放头仅
    // 标尺拖拽生效（上方 y<=rulerHeight+toolbarHeight 分支）。内容区空白
    // 现在只清除选择（上方已做），不再选播放头。
    if(item.isValid() && !item.parent().isValid()) {
        m_playheadSelected = false;
        // ---- 片段外缘按下（2026-11-11 "向外判断"定案）----------------------
        // 贴片段外缘 ±kTrimBandPx 按下也要能抓到拉伸（悬停外扩判定同款
        // 几何）：updateMouseHoverState 外扩分支若判出边缘 → 选中该片段
        // 并进入拉伸拖拽（片段内按下同款状态机；m_mouseUnderClipEdge 已
        // 锁边，mouseHeld 期间不重算）。判不出（真空白）则维持原语义。
        updateMouseHoverState(event);
        if (m_mouseUnderClipEdge == hoverState::LEFT
                || m_mouseUnderClipEdge == hoverState::RIGHT) {
            selectionModel()->setCurrentIndex(m_hoverIndex,
                                              QItemSelectionModel::ClearAndSelect);
            setCursor(Qt::ClosedHandCursor);
            viewport()->update();
            event->accept();
            return;
        }
        return;
    }
    m_playheadSelected = false;

    // 如果点击到了片段
    if(item.isValid() && item.parent().isValid()) {
        if (ctrlOnClip) {
            // ---- Ctrl+点选 = 增删选区（2026-11-27 分组配套多选）--------
            // 不在选区 → 追加；已在 → 摘出。current 跟随被点片段
            //（属性面板/画布高亮显示交互对象）；摘出后清 current——否则
            // 绘制把「current 但未选中」的片段仍画高亮，与选区不一致。
            if (selectionModel()->isSelected(item)) {
                // 【2026-11-27 顺序对调】先清 current、后摘出：Deselect 的
                // 同步 selectionChanged 补绘不能看到悬空 current（否则被摘
                // 片段仍被当 selectedClip 画加深，残留到下一次选中）。
                selectionModel()->setCurrentIndex(QModelIndex(),
                                                  QItemSelectionModel::Current);
                selectionModel()->select(item, QItemSelectionModel::Deselect);
            } else {
                selectionModel()->select(item, QItemSelectionModel::Select);
                selectionModel()->setCurrentIndex(item,
                                                  QItemSelectionModel::Current);
            }
        } else {
            // 设置当前项和选择
            selectionModel()->setCurrentIndex(item, QItemSelectionModel::ClearAndSelect);
            // 分组选中联动（2026-11-27 REAPER 式）：点成员 = 全组选中
            syncGroupSelection(item);
        }
        // ---- 关键帧命中优先（2026-11-05；WATCHOUT 式拖拽 > 片段拖拽）----
        // 向模型询问该点是否落在关键帧标记上（默认不命中）；命中则进入
        // 关键帧拖拽状态，不再设置 ClosedHandCursor/片段拖拽偏移。
        const QRect kfClipRect = visualRect(item).adjusted(0, clipoffset, 0, -clipoffset);
        const AbstractClipModel::KeyframeHit kf = hitKeyframeAt(item, m_mouseStart);
        if (kf.hit) {
            m_keyframeDragClip = static_cast<AbstractClipModel*>(item.internalPointer());
            m_keyframeDragIndex = item;
            m_keyframeDragChannel = kf.channel;
            m_keyframeDragKey = kf.key;
            m_keyframeDragRect = kfClipRect; // 拖拽垂直分量按此矩形换算 local y
            // SizeAll（四向）：水平拖=时间、垂直拖=值（WATCHOUT tween 点语义）
            setCursor(Qt::SizeAllCursor);
            event->accept();
            return;
        }
        // ---- 点击带内空白 = 片段拖拽（2026-11-09 合并关键帧模式）--------
        // 点击加键已退役（加键唯一入口 = 属性面板改值 auto-key）——模型
        // addKeyframeAt 保留接口但实现恒空；点击空白不再消费，直接落回
        // 片段拖拽（ClosedHand + 拖拽偏移）。
        // 拉伸模式按下锁定（2026-11-11）：先按当前点位重算边缘判定——
        // m_mouseUnderClipEdge 随后整个拖拽过程不再变（mouseHeld 期间
        // 不重算悬停），拖拽分支（handleMouseDrag switch）据此选边。
        // 旧实现直接沿用上一次悬停残留值，快速按下会拖错模式。
        updateMouseHoverState(event);
        setCursor(Qt::ClosedHandCursor);
        // μs 域 qint64 直传（2026-11-11：原 toInt() 截断——入点 >35.8min
        // 回绕致移动偏移错位；frameToPoint 参数本就是 qint64）
        m_mouseOffset.setX(frameToPoint(
            m_hoverIndex.data(TimelineRoles::ClipInRole).toLongLong())
            - m_mouseStart.x());
        viewport()->update();
        return;
    }
    if(!item.isValid() && !item.parent().isValid()) {
        // 点击在空白处，不在轨道、片段、播放头上
        m_isPanning = true;
        m_panStart = event->pos();
        // 开始平移前同步一次滚动偏移缓存，避免历史状态不一致
        syncScrollOffsetFromScrollBars();
        m_panInitialOffset = m_scrollOffset;
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }

    
}

/**
 * 鼠标移动事件处理函数
 * 处理鼠标移动时的各种交互行为
 * @param event 鼠标事件对象
 */
void BaseTimelineView::mouseMoveEvent(QMouseEvent *event)
{
    // 处理右键事件
    if (event->button() == Qt::RightButton) {
        QAbstractItemView::mouseMoveEvent(event);
        return;
    }
    // 处理鼠标按住拖动的情况
    if (mouseHeld) {
        handleMouseDrag(event);
        return;
    }

    // 处理鼠标悬停状态
    updateMouseHoverState(event);
    updateCursorShape();
    
    QAbstractItemView::mouseMoveEvent(event);
}

/**
 * 处理鼠标拖动操作
 * @param event 鼠标事件对象
 */
void BaseTimelineView::handleMouseDrag(QMouseEvent *event)
{
    m_mouseEnd = event->pos();

    // ---- 关键帧拖拽（最具体的状态优先判断）----
    // 帧量化：像素 → 片段本地帧（pointToFrame 已四舍五入到整帧）；
    // 片段边界钳制在此完成，邻居升序钳制由模型 moveKeyframe 负责
    // （它最了解自己关键帧的语义）。落点变化经 updateClipGeometry 走
    // 静态缓存局部重绘——菱形/曲线即时跟手。
    // 垂直分量（2026-11-05 曲线编辑带）：片段内 local y 传给模型，由模型
    // 换算为业务值（值域映射是模型知识，视图不做归一化假设）。
    if (m_keyframeDragClip && m_keyframeDragIndex.isValid()) {
        const qint64 absUs = pointToFrame(qMax(0, m_mouseEnd.x() + m_scrollOffset.x()));
        double local = static_cast<double>(absUs - m_keyframeDragClip->start());
        local = qBound(0.0, local, static_cast<double>(qMax<qint64>(1, m_keyframeDragClip->length())));
        const double localY =
            static_cast<double>(m_mouseEnd.y() - m_keyframeDragRect.top());
        m_keyframeDragClip->moveKeyframe(m_keyframeDragChannel, m_keyframeDragKey,
                                         local, localY, m_keyframeDragRect);
        updateClipGeometry(m_keyframeDragIndex);
        event->accept();
        return;
    }

    // 【标记点 2026-12-07】旗标拖拽移位（按下命中后超拖拽阈值=拖标记；
    // 未超阈值时保持 pending，既不 scrub 也不动播放头）
    if (!m_markerDragId.isEmpty()) {
        if (!m_markerDragMoved) {
            if ((event->pos() - m_markerDragStart).manhattanLength()
                < QApplication::startDragDistance())
                return;
            m_markerDragMoved = true;
        }
        getModel()->moveMarker(m_markerDragId,
            pointToFrame(std::max(0, event->pos().x() + m_scrollOffset.x())));
        viewport()->update();
        event->accept();
        return;
    }

    // 处理播放头拖动
    if (m_playheadSelected) {
        movePlayheadToFrame(pointToFrame(std::max(0, m_mouseEnd.x() + m_scrollOffset.x())));

        // U5：深度分档判定收编进共用 updateEdgeScrollDir（±12/±24/±36）
        updateEdgeScrollDir();
        return;
    }
    // 处理画布平移
    if (m_isPanning) {
        const int dx = event->pos().x() - m_panStart.x();
        const int dy = event->pos().y() - m_panStart.y();
        // 仅水平平移
        QPoint newOffset = m_panInitialOffset - QPoint(dx, 0);

        // 约束滚动范围：水平范围由滚动条/视口宽度决定
        const int minX = 0;
        const int maxX = qMax(minX, getTrackWdith() - viewport()->width());
        newOffset.setX(qBound(minX, newOffset.x(), maxX));

        // 通过滚动条驱动平移，避免直接写 m_scrollOffset 导致状态不同步
        if (newOffset != m_scrollOffset) {
            // 滚动条变化会进入 scrollContentsBy，在那里平移缓存。
            setScrollOffsetClamped(newOffset);
        }
        event->accept();
        return;
    }
    if (!selectionModel())
        return;
    const QModelIndexList selectedIndexes = selectionModel()->selectedIndexes();
    if (selectedIndexes.isEmpty())
        return;

    const QModelIndex clipIndex = selectedIndexes.first();
    auto* clip = static_cast<AbstractClipModel*>(clipIndex.internalPointer());
    if (!clip)
        return;

    const bool moving = m_mouseUnderClipEdge == hoverState::CENTER;
    const bool resizing = m_mouseUnderClipEdge == hoverState::LEFT || m_mouseUnderClipEdge == hoverState::RIGHT;
    if (!moving && !resizing)
        return;

    if (!m_interactiveDrag)
        beginClipDrag(clip, clipIndex);

    // Trigger 等固定长度片段会把标题画到几何矩形右侧外（向右约 40px）。
    // 只刷新 visualRect 时，这段旧文字清不掉，拖动就会叠成一串。
    const QRect oldRect = visualRect(clipIndex).adjusted(-4, -4, 124, 4);
    // ---- 磁性吸附（2026-11-09）：候选 = 原点 + 他片段入/出点（跨轨道同权）--
    // 移动时拖拽片段的入/出双边缘竞争吸附（像素距离近者胜）；裁边时仅被拖
    // 的边缘参与。命中后在 paintEvent 画对齐参考线，拖离/松手清除。
    const qint64 prevSnapLine = m_snapLineFrame;
    const QList<qint64> snapCandidates = collectSnapCandidates(clip);

    // ---- 边缘自动横滚（2026-11-10 滚动体感修复）--------------------------
    // 拖动/裁边时鼠标压住视口左右缘 → 内容自动跟随（主流 NLE 语义）。此前
    // 无此机制：片段拖到视口外后既无跟随、拖拽中模型 defer 通知 →
    // m_lengthFrame 冻结 → 滚动 range 冻结，用户无法把片段拉回视口
    //（"无法拉回来"）。松手 performRedraw 会按模型真值重算 range 覆盖。
    // 实现=定时器驱动（构造函数里的 m_edgeScrollTimer）：这里只计算方向并
    // 启停定时器，不逐事件立即滚——真实拖拽 50ms 步进体感流畅，合成事件
    //（sendEvent 不进事件循环）不触发定时器，吸附/探针单测零干扰。
    // U5：恒速改深度分档（越缘越快），判定收编进 updateEdgeScrollDir。
    updateEdgeScrollDir();

    switch (m_mouseUnderClipEdge) {
        case hoverState::CENTER: {
            // 期望新入点（μs）。m_mouseOffset 混合内容 x 与视口 x，但含
            // (mouseEnd - press) 差值，天然滚动不变（与原实现同式）。
            const qint64 desiredStart = pointToFrame(m_mouseEnd.x() + m_mouseOffset.x());
            const qint64 len = clip->length();
            qint64 lineStart = -1, lineEnd = -1;
            const qint64 snappedStart = snapFrame(desiredStart, snapCandidates, &lineStart);
            const qint64 snappedEnd   = snapFrame(desiredStart + len, snapCandidates, &lineEnd);
            qint64 newStart = desiredStart;
            if (lineStart >= 0 && lineEnd >= 0) {
                // 双边缘同时落入阈值：距离小者胜（同一 timescale 下帧距
                // 与像素距等价，直接比较帧距）
                if (qAbs(snappedStart - desiredStart)
                        <= qAbs(snappedEnd - (desiredStart + len))) {
                    newStart = snappedStart;
                    m_snapLineFrame = lineStart;
                } else {
                    newStart = snappedEnd - len;
                    m_snapLineFrame = lineEnd;
                }
            } else if (lineStart >= 0) {
                newStart = snappedStart;
                m_snapLineFrame = lineStart;
            } else if (lineEnd >= 0) {
                newStart = snappedEnd - len;
                m_snapLineFrame = lineEnd;
            } else {
                m_snapLineFrame = -1;
            }
            // 【2026-11-15 跨轨拖拽】鼠标 Y → 目标轨道行（视口→内容坐标，
            // 与下方右键轨道命中同式）；-1（标尺上方/末轨下方）保持原轨。
            // 先换轨再改时间：换轨会重排行结构，随后 moveSelectedClip 内部
            // 从选区现取的索引才是新行。同轨为 no-op；QItemSelectionModel
            // 对 rowsMoved 的映射不可靠，换轨后显式重选，保证后续事件取到
            // 正确选区。
            const int dragContentY = m_mouseEnd.y() + verticalScrollBar()->value()
                                     - contentTop();
            const int dragTargetTrack =
                static_cast<BaseTimeLineModel*>(model())->trackRowAt(dragContentY);
            if (dragTargetTrack >= 0 &&
                getModel()->moveClipToTrack(clip, dragTargetTrack)) {
                // 重选走 m_dragIndex（持久索引，beginMoveRows 已自动重映射
                // 到新轨道子行）——indexForClip 是模型 protected 成员
                if (m_dragIndex.isValid() && selectionModel()) {
                    selectionModel()->select(m_dragIndex,
                                             QItemSelectionModel::ClearAndSelect);
                    // 分组选中联动补挂（2026-11-27）：换轨重选清了组员
                    // 选中，重挂全组（拖拽中组员平移的高亮保持一致）
                    syncGroupSelection(m_dragIndex);
                }
            }
            // ---- 分组拖拽联动（2026-11-27 用户定案 REAPER 式）--------------
            // 拖任一成员 = 全组按同一时间偏移平移（组员各自留在原轨——
            // 跨轨组与 REAPER 同语义；裁边 LEFT/RIGHT 不传播）。delta 以
            // 被拖片段当前 start 为基准逐拍累计（上一拍已写回双方），组内
            // 最小 start（含被拖片段）钳制 delta，保证全组不越 0 且相对
            // 关系不散。吸附作用于被拖片段，全组跟随吸附结果（REAPER 同）。
            const QStringList groupMembers =
                getModel()->groupMemberIdsOf(clip->clipAnchor());
            if (!groupMembers.isEmpty()) {
                qint64 delta = newStart - clip->start();
                // 【2026-11-27 性能】组员索引一轮收集（拖拽高频事件路径：
                // clipIndexById→全轨线性扫，原 minStart 轮+平移轮每事件
                // 两轮×组员数次扫描白付）；QPersistentModelIndex 跨 begin/
                // endReset 自动重映射（换轨安全，与 m_dragIndex 同纪律）。
                struct MemberRef { QPersistentModelIndex idx; qint64 start; };
                QVector<MemberRef> members;
                members.reserve(groupMembers.size());
                qint64 minStart = clip->start();
                for (const QString& gid : groupMembers) {
                    const QModelIndex mi = getModel()->clipIndexById(gid);
                    if (!mi.isValid()) continue;
                    const qint64 st = mi.data(
                        TimelineRoles::ClipInRole).toLongLong();
                    minStart = qMin(minStart, st);
                    members.append({QPersistentModelIndex(mi), st});
                }
                delta = qMax(delta, -minStart);
                newStart = clip->start() + delta; // 组钳制后的实际新起点
                if (delta != 0) {
                    QRegion memberDirty;
                    for (const MemberRef& m : members) {
                        // 指针对比定位被拖片段自身（换轨后行号失真防御）；
                        // 组员与被拖片段同指针即跳过。
                        if (m.idx.internalPointer() == clip)
                            continue;
                        const QRect mOldRect =
                            visualRect(m.idx).adjusted(-4, -4, 124, 4);
                        getModel()->setData(
                            m.idx, m.start + delta,
                            TimelineRoles::ClipPosRole);
                        // 组员脏矩形（拖拽中模型 defer 通知，静态缓存补绘
                        // 与被拖片段同口径：旧∪新矩形走 repaintStaticCache）
                        memberDirty += mOldRect.united(
                            visualRect(m.idx).adjusted(-4, -4, 124, 4));
                    }
                    if (!memberDirty.isEmpty()) {
                        repaintStaticCache(memberDirty);
                        viewport()->update(memberDirty.boundingRect());
                    }
                }
            }
            moveSelectedClip(newStart, m_mouseEnd.y() + m_mouseOffset.y());
            break;
        }
        case hoverState::LEFT: {
            const qint64 desired = pointToFrame(m_mouseEnd.x() + m_scrollOffset.x());
            qint64 line = -1;
            const qint64 snapped = snapFrame(desired, snapCandidates, &line);
            m_snapLineFrame = line;
            getModel()->setData(clipIndex, snapped, TimelineRoles::ClipInRole);
            break;
        }
        case hoverState::RIGHT: {
            const qint64 desired = pointToFrame(m_mouseEnd.x() + m_scrollOffset.x());
            qint64 line = -1;
            const qint64 snapped = snapFrame(desired, snapCandidates, &line);
            m_snapLineFrame = line;
            getModel()->setData(clipIndex, snapped, TimelineRoles::ClipOutRole);
            break;
        }
        default:
            break;
    }
    // 吸附参考线出现/消失/移位：线可能远离片段矩形，下方脏矩形覆盖不到。
    // P2（timeline-draw-zoom-review）：只重绘新旧线位置的窄条带（1px 线
    // ±2px 余量），替代整页 update——拖拽中吸附线频繁进出，整页重绘曾是
    // 拖拽帧耗的大头。paintEvent 的 clip 自动收窄到 update 区域，静态缓存
    // blit 与动态层绘制都只做条带。
    if (m_snapLineFrame != prevSnapLine) {
        const int pad = 2;
        const int vh = viewport()->height();
        QRegion strip;
        if (prevSnapLine >= 0) {
            const int x = frameToPoint(prevSnapLine) - scrollX();
            strip += QRect(x - pad, 0, pad * 2 + 1, vh);
        }
        if (m_snapLineFrame >= 0) {
            const int x = frameToPoint(m_snapLineFrame) - scrollX();
            strip += QRect(x - pad, 0, pad * 2 + 1, vh);
        }
        viewport()->update(strip); // 都为空（-1→-1 不可能；均 <0 越界）时 no-op
    }
    // 换轨后 clipIndex 行号失真——脏矩形取持久索引（beginMoveRows 自动
    // 重映射，恒指向片段当前位置；drag 结束后回退 clipIndex 防御）
    const QModelIndex liveIndex = m_dragIndex.isValid() ? QModelIndex(m_dragIndex)
                                                        : clipIndex;
    const QRect nextRect = visualRect(liveIndex).adjusted(-4, -4, 124, 4);
    viewport()->update(oldRect.united(nextRect));
}

void BaseTimelineView::beginClipDrag(AbstractClipModel* clip, const QModelIndex& index)
{
    if (!clip || !index.isValid() || !Model || m_interactiveDrag)
        return;
    m_interactiveDrag = true;
    m_dragClip = clip;
    m_dragIndex = index;
    m_snapLineFrame = -1; // 新拖拽开始：清上一轮参考线
    // 撤销会话标签（2026-11-26 拖拽真会话）：按交互语义区分——
    // CENTER=整段移动、LEFT/RIGHT=入点/出点裁边（m_mouseUnderClipEdge
    // 在 handleMouseDrag 判定后进入本函数，值已锁定）。标签随会话钩子
    // 传给模型（adapter 虚分派接管 → SceneHistory::beginEdit 冻结
    // 基线），拖拽全程一条历史。
    Model->beginInteractiveGeometryChange(
        clip, m_mouseUnderClipEdge == hoverState::CENTER
                  ? tr("移动片段")
                  : tr("裁边片段"));
    // 不在 QAbstractScrollArea 上 grabMouse。按下时鼠标已经由视口捕获，
    // 再抢到外层视图会让松手事件到不了 mouseReleaseEvent，拖拽无法结束。
    m_staticCacheDirty = true;
}

void BaseTimelineView::finishClipDrag()
{
    if (!m_interactiveDrag)
        return;
    m_interactiveDrag = false;
    // 边缘自动横滚随拖拽结束停止（2026-11-10）
    m_edgeScrollDir = 0;
    if (m_edgeScrollTimer && m_edgeScrollTimer->isActive())
        m_edgeScrollTimer->stop();
    m_dragClip = nullptr;
    m_dragIndex = QPersistentModelIndex();
    // dataChanged 会按旧位置和新位置补进缓存，避免松手后再整页重建。
    if (Model)
        Model->endInteractiveGeometryChange();
    // 吸附参考线随拖拽结束消失（release/leave 两路都经此处收尾）
    if (m_snapLineFrame >= 0) {
        m_snapLineFrame = -1;
        if (viewport())
            viewport()->update();
    }
}

// ---- 磁性吸附（2026-11-09 用户需求：片段拖拽对齐）实现 --------------------

QList<qint64> BaseTimelineView::collectSnapCandidates(const AbstractClipModel* exclude) const
{
    // 候选 = 时间线原点 + 全部轨道全部片段的入/出点。
    // 跨轨道同权：邻轨片段边缘同样吸附（用户需求"相邻的轨道间片段拖拽
    // 时有对齐效果"）。重复候选无害（最近距离搜索，先到先得）。
    QList<qint64> candidates;
    if (!Model)
        return candidates;
    candidates.append(0);
    for (int row = 0; row < Model->rowCount(); ++row) {
        const QModelIndex trackIndex = Model->index(row, 0);
        const auto* track = static_cast<const TrackData*>(trackIndex.internalPointer());
        if (!track)
            continue;
        for (const AbstractClipModel* c : track->clips) {
            if (!c || c == exclude)
                continue;
            candidates.append(c->start());
            candidates.append(c->end());
        }
    }
    // 【2026-12-07 标记点】标记点入候选：片段拖拽可吸附标尺书签
    //（演出节拍锚；Jump 目标通常落在 marker 上）
    for (const RulerMarker& m : collectRulerMarkers())
        candidates.append(m.timeUs);
    return candidates;
}

qint64 BaseTimelineView::snapFrame(qint64 desired, const QList<qint64>& candidates, qint64* snapLine) const
{    *snapLine = -1;
    if (!m_snapEnabled)
        return desired;
    // 像素阈值 → 时刻阈值（随缩放换算）：任何缩放下吸附半径手感一致
    const qint64 thr = qMax<qint64>(1, qRound64(static_cast<double>(m_snapThresholdPx) / m_timescale));
    qint64 best = desired;
    qint64 bestDist = thr + 1;
    for (qint64 c : candidates) {
        const qint64 d = qAbs(desired - c);
        if (d <= thr && d < bestDist) {
            bestDist = d;
            best = c;
            *snapLine = c;
        }
    }
    return best;
}

void BaseTimelineView::drawSnapLine(QPainter* painter) const
{
    if (m_snapLineFrame < 0 || !viewport())
        return;
    const int x = frameToPoint(m_snapLineFrame) - m_scrollOffset.x();
    if (x < 0 || x > viewport()->width())
        return;
    painter->save();
    QPen pen(m_snapLineColor, 1);
    pen.setStyle(Qt::DashLine); // 虚线：与播放头实线区分（临时参考线语义）
    painter->setPen(pen);
    painter->drawLine(x, contentTop(), x, viewport()->height());
    painter->restore();
}

// ---------------------------------------------------------------------------
// 【2026-12-07 标记点】标尺书签实体三件套（收集/绘制/命中）。
// 数据 = 模型 markers()（BaseTimeLineModel 容器，唯一事实源；持久化 =
// ms::Timeline.markers 经适配器 onMarkersChanged 落盘）。旗标画在标尺
// 下部：倒三角 + 名字 + 贯穿内容区的淡青虚参考线。点击旗标 = 播放头
// 跳转；标尺右键 = 打点/删点（Jump 面板下拉引用 marker 作跳转目标）。
// ---------------------------------------------------------------------------
QList<BaseTimelineView::RulerMarker> BaseTimelineView::collectRulerMarkers() const
{
    QList<RulerMarker> out;
    auto* tlModel = static_cast<BaseTimeLineModel*>(model());
    if (!tlModel)
        return out;
    for (const auto& mk : tlModel->markers()) {
        RulerMarker m;
        m.id     = mk.id;
        m.name   = mk.name;
        m.timeUs = mk.timeUs;
        out.append(m);
    }
    return out;
}

void BaseTimelineView::drawRulerMarkers(QPainter* painter) const
{
    if (!viewport())
        return;
    const int scrollX = this->scrollX();
    const int stripBottom = toolbarHeight + rulerHeight; // 标尺条底
    const int viewRight = scrollX + viewport()->width();
    const QColor flagColor(0x2E, 0x9E, 0x8F); // 青绿（标记语义；与播放头/
                                              // 琥珀吸附线/片段色系均不撞）
    const QColor flagBright(0x3F, 0xD6, 0xC2); // 加亮同系（旗面/描边）

    for (const RulerMarker& m : collectRulerMarkers()) {
        const int x = frameToPoint(m.timeUs) - scrollX;
        if (x < -40 || x > viewRight + 40)
            continue;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        // ---- 参考线（贯穿内容区；淡青虚线，与琥珀吸附线/播放头区分）----
        QPen gpen(flagColor, 1);
        gpen.setStyle(Qt::DashLine);
        gpen.setColor(QColor(flagColor.red(), flagColor.green(),
                             flagColor.blue(), 80));
        painter->setPen(gpen);
        painter->drawLine(x, stripBottom, x, viewport()->height());
        // ---- 水滴 pin（下尖指标记时刻；矮胖造型 ~12px——不抢标尺空间，
        //      地图标记语义一眼可辨；中心白点提亮）----
        QPainterPath pin;
        pin.moveTo(x, stripBottom - 1); // 下尖 = 时刻
        pin.cubicTo(x - 5.5, stripBottom - 6.5,
                    x - 4.5, stripBottom - 13.5, x, stripBottom - 13.5);
        pin.cubicTo(x + 4.5, stripBottom - 13.5,
                    x + 5.5, stripBottom - 6.5, x, stripBottom - 1);
        painter->setPen(QPen(flagBright, 1));
        painter->setBrush(flagColor);
        painter->drawPath(pin);
        painter->setPen(Qt::NoPen);
        painter->setBrush(Qt::white);
        painter->drawEllipse(QPointF(x, stripBottom - 9), 1.7, 1.7);
        // ---- 名字（透明背景——【2026-12-08 用户定案】无底色块；加粗亮色
        //      字直接落在时间轴上，pin 右侧）----
        if (!m.name.isEmpty()) {
            QFont f = painter->font();
            f.setPixelSize(9);
            f.setBold(true);
            painter->setFont(f);
            painter->setPen(flagBright);
            painter->drawText(x + 8, stripBottom - 5, m.name);
        }
        painter->restore();
    }
}

BaseTimelineView::RulerMarker BaseTimelineView::rulerMarkerAt(const QPoint& pos) const
{
    const int stripBottom = toolbarHeight + rulerHeight;
    if (pos.y() < stripBottom - 14 || pos.y() > stripBottom)
        return {}; // 只认旗标条带（不抢标尺 scrub 手势）
    const int scrollX = this->scrollX();
    for (const RulerMarker& m : collectRulerMarkers()) {
        const int x = frameToPoint(m.timeUs) - scrollX;
        // 命中区 = 旗杆 ±10px（盖住旗面；名牌文字不参与命中——旗标密集
        // 时防误吞 scrub）
        if (pos.x() >= x - 10 && pos.x() <= x + 10)
            return m;
    }
    return {};
}

// ---- 拉伸方向光标（2026-11-11 用户定案：光标本身分左右 > 边缘绿条）--------

namespace {
// 拉伸判定带（像素）——固定值不随缩放（用户定案：缩放改变的是片段像素宽，
// 判定带恒定才能保证片段极窄时依然准确抓到边缘）。跨边语义：内侧 band+
// 外侧 band 都算"贴边"（光标贴片段外缘也判拉伸——窄片段不再需要瞄准
// 几像素的本体）。
constexpr int kTrimBandPx = 6;

// 自定义 trim 光标：中竖线（压在被拉的边缘上）+ 单侧三角（指示拖动方向）。
// 白身黑边——深/浅色轨道上都可见。QCursor 按值持有 pixmap，懒构造一次。
// 32 逻辑像素（2026-11-11 用户反馈 16 太小）+ 按 devicePixelRatio 物理超
// 采样绘制（1x/2x 屏都清晰；热点恒在竖线中心）。
QCursor makeTrimCursor(bool left, qreal dpr)
{
    const int phys = qRound(32 * dpr);
    QPixmap pm(phys, phys);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    // 中竖线（热点处，pointer 落点=被拉边缘）：4 逻辑 px 宽黑底 + 2px 白芯
    p.fillRect(14, 6, 4, 20, Qt::black);
    p.fillRect(15, 7, 2, 18, Qt::white);
    // 单侧三角箭头：左缘光标朝左、右缘光标朝右（拖动方向预告）
    QPolygonF tri;
    if (left)  tri << QPointF(4, 16)  << QPointF(13.5, 9)  << QPointF(13.5, 23);
    else       tri << QPointF(27, 16) << QPointF(17.5, 9)  << QPointF(17.5, 23);
    p.setPen(QPen(Qt::black, 2));
    p.setBrush(Qt::white);
    p.drawPolygon(tri);
    p.end();
    // 热点=竖线中心（与悬停判定的 event->pos() 同点位，视觉零偏移）
    return QCursor(pm, 16, 16);
}
} // namespace



// ---- 关键帧子元素命中/拖拽（2026-11-05 Tween 集成）实现 --------------------

AbstractClipModel::KeyframeHit BaseTimelineView::hitKeyframeAt(
        const QModelIndex& index, const QPoint& pos) const
{
    if (!index.isValid() || !index.parent().isValid())
        return {};
    auto* clip = static_cast<AbstractClipModel*>(index.internalPointer());
    if (!clip)
        return {};
    // 与 drawTracks / paintEvent 直绘完全同一套片段矩形（clipoffset 内缩
    // 的"浮起"外观）——关键帧命中坐标才能和画出来的菱形逐像素对上。
    const QRect clipRect = visualRect(index).adjusted(0, clipoffset, 0, -clipoffset);
    if (!clipRect.contains(pos))
        return {};
    // 是否可交互由模型自决（2026-11-09 合并关键帧模式：有键片段的片段带
    // 是主编辑界面；无键片段模型恒不命中——"一处守卫"移交模型 hasTweenKeys）
    return clip->hitKeyframe(pos - clipRect.topLeft(), clipRect);
}

void BaseTimelineView::finishKeyframeDrag()
{
    if (!m_keyframeDragClip)
        return; // 未处于关键帧拖拽：no-op
    m_keyframeDragClip = nullptr;
    m_keyframeDragIndex = QPersistentModelIndex();
    m_keyframeDragChannel = -1;
    m_keyframeDragKey = -1;
    m_keyframeDragRect = QRect();
    updateCursorShape(); // m_mouseUnderClipEdge 仍持旧值，悬停判定下一拍会重算
}

/**
 * 更新鼠标悬停状态
 * @param event 鼠标事件对象
 *
 * 拉伸边缘判定（2026-11-11 用户定案"向外判断"）：
 *   * 判定带 = 跨边内外各 kTrimBandPx（固定像素，不随缩放）——光标贴在
 *     片段**外侧**边缘也能抓到拉伸，片段再窄无须瞄准几像素的本体；
 *   * 片段内路径：indexAt 命中（含 <15px 最小命中宽扩展）→ 菱形优先 →
 *     跨边带内近缘优先（dL/dR 取绝对值比远近）；
 *   * 片段外路径：indexAt 未命中片段时，同轨道 ±kTrimBandPx 帧域窗口
 *     搜最近边缘（间隙贴边/宽片段外缘都能判定）；
 *   * 窄片段（≤2×band）中线二分保持——左半恒左缘、右半恒右缘。
 */
void BaseTimelineView::updateMouseHoverState(QMouseEvent *event)
{
    QPoint pos = event->pos();
    // 拉伸边缘高亮（2026-11-11）：变化检测用——旧状态/旧悬停片段的边缘
    // 条带需要在状态切换时擦除
    const hoverState oldEdge = m_mouseUnderClipEdge;
    const QModelIndex oldHover = m_hoverIndex;
    m_hoverIndex = indexAt(pos);
    QRect rect = visualRect(m_hoverIndex);

    // 默认情况下无悬浮状态
    m_mouseUnderClipEdge = hoverState::NONE;

    // 检查是否悬停在片段上
    if (m_hoverIndex.isValid() && m_hoverIndex.parent().isValid())
     {
        // 获取片段对象
        AbstractClipModel* clip = static_cast<AbstractClipModel*>(m_hoverIndex.internalPointer());
        if (!clip) {
            return;
        }
        // 设置悬停状态为中心
        m_mouseUnderClipEdge = hoverState::CENTER;
        // ---- 关键帧菱形悬停优先于边缘 resize（菱形是小目标，必须抢在
        // 整条左/右边缘判定之前；未命中则落回边缘/中心判定）----
        if (hitKeyframeAt(m_hoverIndex, pos).hit) {
            m_mouseUnderClipEdge = hoverState::KEYFRAME;
            return;
        }
        // 检查是否可调整大小的片段
        if (clip->isResizable()) {
            // ---- 跨边判定带（2026-11-11 "向外判断"定案）------------------
            // dL/dR 为负 = 光标在片段外侧（indexAt 的最小命中宽扩展把
            // <15px 窄片段的外侧点击也带进本分支，负值参与近缘比较自然
            // 归位）。固定 kTrimBandPx 像素带，不随缩放。
            const int w  = rect.width();
            const int dL = pos.x() - rect.left();
            const int dR = rect.right() - pos.x();
            if (w <= 2 * kTrimBandPx) {
                // 窄片段（判定带互相覆盖且溢出片段本体）：中线二分，
                // 左半恒左缘、右半恒右缘，物理上无歧义
                if (pos.x() * 2 <= rect.left() + rect.right())
                    m_mouseUnderClipEdge = hoverState::LEFT;
                else
                    m_mouseUnderClipEdge = hoverState::RIGHT;
            }
            // 带内近缘优先：同时落入左右带（间隙极窄时）取更近侧
            else if (qAbs(dL) <= kTrimBandPx && qAbs(dL) <= qAbs(dR)) {
                m_mouseUnderClipEdge = hoverState::LEFT;
            }
            else if (qAbs(dR) <= kTrimBandPx) {
                m_mouseUnderClipEdge = hoverState::RIGHT;
            }
        }
    }
    else if (pos.y() >= contentTop() && model()) {
        // ---- 片段外：外扩带查找（光标贴片段外缘 ±band 也能抓到拉伸）----
        // indexAt 只在片段矩形（含窄片段最小命中宽扩展）内命中；宽片段
        // 外缘与片段间隙的光标落点走这里——按"边缘距离最近"归位。
        const int contentY = pos.y() + verticalScrollBar()->value() - contentTop();
        const int row = static_cast<BaseTimeLineModel*>(model())->trackRowAt(contentY);
        if (row >= 0 && row < model()->rowCount()) {
            const QModelIndex trackIndex = model()->index(row, 0);
            const QRect trackRect = visualRect(trackIndex);
            if (trackRect.contains(pos)) {
                auto* track = static_cast<TrackData*>(trackIndex.internalPointer());
                const int contentX = pos.x() + horizontalScrollBar()->value();
                // ±band 帧域过滤窗口（qint64——μs 反算量级防御，同 click 命中）
                const qint64 frameLo = pointToFrame(qMax(0, contentX - kTrimBandPx)) - 1;
                const qint64 frameHi = pointToFrame(contentX + kTrimBandPx) + 1;
                QList<int> clipRows;
                clipRowsInFrameRange(track, frameLo, frameHi, clipRows);
                int bestDist = 1 << 30;
                for (int clipRow : clipRows) {
                    const QModelIndex ci = model()->index(clipRow, 0, trackIndex);
                    auto* clip = static_cast<AbstractClipModel*>(ci.internalPointer());
                    if (!clip || !clip->isResizable()) continue;
                    const QRect r = visualRect(ci);
                    if (!r.isValid()) continue;
                    // 光标到该片段左右缘的距离（间隙贴边时两侧片段都入
                    // 选，取边缘距离最近者；区间内光标已被 indexAt 分支
                    // 处理，qAbs 使内外侧判定几何一致）
                    const int dL = qAbs(pos.x() - r.left());
                    const int dR = qAbs(r.right() - pos.x());
                    const int   dist   = qMin(dL, dR);
                    const hoverState edge = dL <= dR ? hoverState::LEFT
                                                     : hoverState::RIGHT;
                    if (dist < bestDist) {
                        bestDist  = dist;
                        m_hoverIndex        = ci;
                        m_mouseUnderClipEdge = edge;
                    }
                }
            }
        }
    }

    // ---- 拉伸边缘高亮的状态变化刷新：新旧悬停片段的左右缘窄条带重绘
    // （高亮条出现/消失/跨片段移动都覆盖；条带 2px 高亮 ±2px 余量）----
    if (oldEdge != m_mouseUnderClipEdge || oldHover != m_hoverIndex) {
        const int vh = viewport()->height();
        QRegion dirty;
        const auto addEdgeStrips = [this, &dirty, vh](const QModelIndex& idx) {
            if (!idx.isValid() || !idx.parent().isValid())
                return;
            const QRect r = visualRect(idx);
            if (!r.isValid())
                return;
            dirty += QRect(r.left() - 2, 0, 6, vh);
            dirty += QRect(r.right() - 3, 0, 6, vh);
        };
        addEdgeStrips(oldHover);
        addEdgeStrips(m_hoverIndex);
        if (!dirty.isEmpty())
            viewport()->update(dirty);
    }
}

/**
 * 根据鼠标悬停状态更新鼠标指针形状
 */
void BaseTimelineView::updateCursorShape()
{
    switch (m_mouseUnderClipEdge) {
        case hoverState::LEFT:
            // 拉伸方向光标（2026-11-11 用户定案替代边缘绿条）：中竖线+朝左
            // 三角——指针落点即被拉边缘，方向一眼可辨
            setCursor(makeTrimCursor(/*left=*/true, devicePixelRatioF()));
            break;
        case hoverState::RIGHT:
            setCursor(makeTrimCursor(/*left=*/false, devicePixelRatioF()));
            break;
        case hoverState::KEYFRAME:
            // 关键帧（曲线编辑带）：四向箭头——水平拖=时间、垂直拖=值
            //（WATCHOUT tween point 双向拖拽语义，2026-11-05 升级）
            setCursor(Qt::SizeAllCursor);
            break;
        case hoverState::CENTER:
            setCursor(Qt::OpenHandCursor);
            break;
        case hoverState::NONE:
        default:
            unsetCursor();
            break;
    }
}

void BaseTimelineView::dragEnterEvent(QDragEnterEvent *event)
{
    // 【2026-11-20 通道收口】只接受两类合法拖拽：OSC 地址（工具栏/消息
    // 列表拖出）与媒体库媒体导入（自有 mime）。资源管理器直拖 urls 不
    // 再放行——媒体必须先入库再拖出，时间轴无法区分 urls 来源是本关闭
    // 通道的根因。
    const QMimeData* mime = event->mimeData();
    const bool acceptable = mime->hasFormat(OscAddressMime::kMimeType)
                         || mime->hasFormat(MediaImportMime::kMimeType);
    if (acceptable) {
        event->acceptProposedAction();
        m_isSupportMedia = true;
    } else {
        event->ignore();
        m_isSupportMedia = false;
    }
}

void BaseTimelineView::dragMoveEvent(QDragMoveEvent *event)
{
    m_lastDragPos = event->position().toPoint();

    // 检查当前位置是否在轨道上
    QModelIndex trackIndex;

    // 排除工具栏和标尺区域
    if (m_lastDragPos.y() < rulerHeight + toolbarHeight) {
        event->ignore();
        m_isSupportMedia = false;
        return;
    }

    // 查找轨道
    bool onTrack = false;
    for (int i = 0; i < getModel()->rowCount(); i++) {
        if (visualRect(getModel()->index(i, 0)).contains(m_lastDragPos)) {
            trackIndex = getModel()->index(i, 0);
            onTrack = true;
            break;
        }
    }
    if (onTrack) {

        // 获取文件类型。【2026-11-15 轨道去类型化】不再与轨道类型比较——
        // 任意可识别媒体可落任意轨道，片段类型跟片段走（由素材种类映射）
        QString fileType = isMimeAcceptable(event->mimeData());

        // 文件类型可识别即接受拖动
        if (!fileType.isEmpty()) {
            m_isSupportMedia = true;
            event->acceptProposedAction();

        }
        else {
            // 不可识别（非媒体文件）拒绝拖动
            m_isSupportMedia = false;
            event->ignore();
            unsetCursor();
        }

    } else {
        QAbstractItemView::dragMoveEvent(event);
    }
}

void BaseTimelineView::dropEvent(QDropEvent *event)
{
    if(m_isSupportMedia){
        m_lastDragPos = event->position().toPoint();
        QModelIndex trackIndex;
        QRect rullerRect(-m_scrollOffset.x(),0,viewport()->width() + m_scrollOffset.x(),rulerHeight);
        /* If above or on the ruler drop on the first track*/
        if(m_lastDragPos.y()<0 || rullerRect.contains(m_lastDragPos)){
            if(getModel()->rowCount()>0)
                trackIndex = model()->index(0, 0);
        }else{
            /* Find track at drop point */
            for(int i = 0; i < getModel()->rowCount(); i++){
                if (visualRect(getModel()->index(i, 0)).contains(m_lastDragPos)){
                    trackIndex = getModel()->index(i,0);
                }
            }
        }
        /* If dropped out side of tracks */
        if(!trackIndex.isValid()){
            return;
        }
        // 【2026-11-18 修】pointToFrame 参数是内容坐标——视口 x 须加水平
        // 滚动偏移（同 684/1292 等调用点；漏加则向右滚动后拖入落点
        // 系统性偏早滚动量/timescale）
        const qint64 posUs = pointToFrame(m_lastDragPos.x() + m_scrollOffset.x());

        // OSC 地址拖拽 → Control 片段（模型虚钩子；适配层覆写写
        // control_messages 指令表）。【2026-11-15 恢复】合并前
        // TimeLineView::dropEvent 的 applyDroppedMedia 同语义后继。
        if (event->mimeData()->hasFormat(OscAddressMime::kMimeType)) {
            OSCMessage msg;
            if (!OscAddressMime::decode(event->mimeData(), msg))
                return; // mime 存在但解码失败（旧生产端序列化）：防御丢弃
            getModel()->onDropOscAddress(trackIndex.row(), posUs, msg);
            viewport()->update();
            return;
        }

        // 拖入文件 → 模型虚钩子（2026-11-11：文件路径不再丢弃——默认实现
        // 仍建占位片段；适配层覆写完成"导入+绑定+按素材时长设长"）
        // 【2026-11-20 通道收口】路径从自有 mime 解码——资源管理器直拖
        // urls 已被 dragEnter 拒收，此处只处理媒体库拖出的合法载荷；
        // 空载荷（mime 在但路径空）防御丢弃。
        const QString dropFile = MediaImportMime::decodePath(event->mimeData());
        if (dropFile.isEmpty())
            return;
        getModel()->onDropMediaFile(trackIndex.row(), posUs, dropFile);
        viewport()->update();

    }else{
        QAbstractItemView::dropEvent(event);
    }
}

 bool BaseTimelineView::eventFilter(QObject *watched, QEvent *event)
 {
      if (event->type() == QEvent::KeyPress) {
          QKeyEvent *keyEvent = static_cast<QKeyEvent*>(event);
          // 【2026-11-18 修】selectionModel 在 showEvent 才兜底创建——
          // 未 show 前收到按键事件此处解引用必空崩（同 1031 判空纪律）；
          // 原处声明的 list 全函数零使用，一并删除
          if (watched != this || selectionModel() == nullptr)
              return QObject::eventFilter(watched, event);
          switch (keyEvent->key()){
              case Qt::Key_Right :
                  // 【2026-11-27 修复】dx 是 μs 域——原传 ±1（1μs）视觉
                  // 零位移形同虚设；按帧量化 ±1 帧（kFrameUs=40ms，PAL）
                  moveSelectedClip(QtTimeline::kFrameUs, 0, false);
                  return true;  // 统一返回 true
              case Qt::Key_Left:
                  moveSelectedClip(-QtTimeline::kFrameUs, 0, false);
                  return true;
              case Qt::Key_G:
                  // 分组（2026-11-27 用户定案 REAPER 式）：Ctrl+G = 选中
                  // 片段建组/解组切换（模型 toggleGroupOfClips 判定）
                  if (keyEvent->modifiers() & Qt::ControlModifier) {
                      toggleGroupOnSelection();
                      return true;
                  }
                  break;
              case Qt::Key_Delete: {
                  // 分组选中联动后 Delete = 删除全部选中片段（组员被联动
                  // 选中 → 整组删除自然成立；单选行为不变）。持久索引
                  // 快照先行——行删除后 QPersistentModelIndex 自动重映射，
                  // 逐个删除仍指向正确片段。
                  QList<QPersistentModelIndex> doomed;
                  const QModelIndexList sel = selectionModel()->selectedIndexes();
                  for (const QModelIndex& idx : sel)
                      if (idx.parent().isValid())
                          doomed << idx;
                  if (doomed.isEmpty()) {
                      const QModelIndex cur = selectionModel()->currentIndex();
                      if (cur.isValid() && cur.parent().isValid())
                          doomed << cur;
                  }
                  for (const QPersistentModelIndex& idx : doomed)
                      if (idx.isValid())
                          getModel()->onDeleteClip(idx);
                  // 清除选择并发送 nullptr
                  selectionModel()->clearSelection();
                  viewport()->update();
                  return true;
              }
              case Qt::Key_Home:
                  // 一键回片头（2026-11-10 滚动体感修复："拉不回来"的兜底）
                  horizontalScrollBar()->setValue(0);
                  return true;
              case Qt::Key_End:
                  // 一键跳内容末端
                  horizontalScrollBar()->setValue(
                      horizontalScrollBar()->maximum());
                  return true;
              default:
                  break;
          }
      }
      return QObject::eventFilter(watched, event);
 }

void BaseTimelineView::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    syncScrollOffsetFromScrollBars();
    ensureStaticCache();

    QPainter painter(viewport());
    if (!m_staticCache.isNull())
        painter.drawPixmap(QPoint(0, 0), m_staticCache);
    if (m_interactiveDrag && m_dragClip && m_dragIndex.isValid()) {
        const QRect clipRect = visualRect(m_dragIndex).adjusted(0, clipoffset, 0, -clipoffset);
        const bool selected = selectionModel() && selectionModel()->isSelected(m_dragIndex);
        m_dragClip->paint(&painter, clipRect, selected);
        // 分组徽标随拖拽动态层（2026-11-27）：被拖片段是组员则同样标识
        if (!getModel()->groupMemberIdsOf(m_dragClip->clipAnchor()).isEmpty())
            drawGroupBadge(&painter, clipRect);
    }
    drawSnapLine(&painter); // 磁性吸附对齐参考线（拖拽且吸附命中时出现）
    drawRulerMarkers(&painter); // 标尺标记点旗标（2026-12-07；模型实体）
    drawPlayhead(&painter);

    if (Model)
        m_paintedPlayheadUs = Model->getPlayheadPos();
}

void BaseTimelineView::drawBackground(QPainter* painter, const QRect& rect)
{
    // 绘制背景
    painter->fillRect(rect, m_timelineBgColor);

    // 设置分割线颜色并绘制轨道分隔线
    painter->setPen(m_timelineSeparatorColor);
    int firstRow = 0;
    int lastRow = -1;
    visibleTrackRange(firstRow, lastRow);
    if (lastRow < firstRow)
        return;
    auto* tlModel = static_cast<BaseTimeLineModel*>(model());
    for (int i = qMax(0, firstRow - 1); i <= lastRow; ++i) {
        // 分隔线 y = 前面各行高之和（前缀和 O(1)；2026-11-15 提升出循环）
        const int trackSplitter = tlModel->trackRowY(i + 1)
                                  + contentTop() - m_scrollOffset.y();
        if (trackSplitter < contentTop() || trackSplitter > rect.bottom())
            continue;
        painter->drawLine(0, trackSplitter, rect.width(), trackSplitter);
    }
}

void BaseTimelineView::drawVerticalTimeLines(QPainter* painter, const QRect& rect)
{
    // 2026-11-06 轨道展开：垂直网格线延伸到全部行高之和（展开行计入）
    int lineheight = static_cast<BaseTimeLineModel*>(model())->totalTracksHeight() + contentTop();

    // 计算刻度间隔（μs 漂亮档位；2026-11-10 微秒原生）
    const qint64 stepUs = calculateTimeStepUs();

    // 计算起始和结束位置（像素）
    qint64 firstUs = pointToFrame(m_scrollOffset.x());
    firstUs -= (firstUs % stepUs);
    const int startMarker = frameToPoint(firstUs);
    const int endMarker = rect.width() + m_scrollOffset.x();

    /**
     * P7（timeline-draw-zoom-review）：竖线 y 修正。
     * 旧实现起点写死 rulerHeight（把线画进工具栏/标尺区，靠绘制顺序掩盖），
     * 终点 lineheight 未减 scrollY（纵向滚动后线越出内容底伸进空白区）。
     * 修正：起点 = 标尺之下；终点 = 内容底转视口坐标后夹住视口。
     */
    const int lineTop = std::max(contentTop(), rect.top());
    const int lineBottom = std::min(lineheight - m_scrollOffset.y(), rect.bottom());
    if (lineBottom < lineTop)
        return;

    // 绘制垂直时间线（整数 tick 序号步进，消浮点累加的累积误差）
    // U7（timeline-draw-zoom-review）：主格像素间距足够宽时（与标尺文本
    // 同阈值），每主格内画 1/5 分格淡线——深放大（上限 1e-3）时
    // 帧级/子帧级编辑的定位参照。子格 = 分隔色 40% 透明度。
    const double pxStep = m_timescale * static_cast<double>(stepUs);
    const bool drawSubTicks = pxStep >= 80.0;
    QPen subPen = painter->pen();
    if (drawSubTicks) {
        QColor c = m_timelineSeparatorColor;
        c.setAlpha(c.alpha() * 2 / 5);
        subPen.setColor(c);
    }
    for (qint64 k = 0;; ++k) {
        const int x = static_cast<int>(static_cast<double>(startMarker) + static_cast<double>(k) * pxStep);
        if (x >= endMarker)
            break;
        if (drawSubTicks) {
            painter->setPen(subPen);
            for (int j = 1; j < 5; ++j) {
                const int sx = static_cast<int>(
                    static_cast<double>(x) + static_cast<double>(j) * pxStep / 5.0);
                if (sx >= endMarker)
                    break;
                painter->drawLine(sx - m_scrollOffset.x(), lineTop,
                                  sx - m_scrollOffset.x(), lineBottom);
            }
            painter->setPen(m_timelineSeparatorColor);
        }
        painter->drawLine(x - m_scrollOffset.x(), lineTop,
                          x - m_scrollOffset.x(), lineBottom);
    }
}

qint64 BaseTimelineView::calculateTimeStepUs() const
{
    /**
     * 函数说明（2026-11-10 微秒原生）：
     * - 根据当前 m_timescale（像素/μs）和字体大小，计算一个不会导致标签
     *   重叠的时间步长（μs）。
     * - 从"漂亮时间档位"（100ms/250ms/500ms/1s/2s/5s/10s/30s/60s/5min/
     *   10min/30min/1h）中选取第一个不小于最小像素间距的档位。
     * - 2026-11-10 冗余清理：删除未使用的 frameRate 形参（μs 档位与
     *   帧率无关——帧域时代按帧步进才需要它）。
     */

    // 估算标签的最小像素间距：与字体大小相关（hh:mm:ss:mmm 文本较宽，
    // 与 drawTimeMarkers 的 canDrawText 阈值保持同一口径）
    const int minPixelSpacing = qMax(80, static_cast<int>(fontSize * 4.0));

    // 像素间距 => 时间间距（μs；ceil 保证足够间距）
    const qint64 stepByPixels = qMax<qint64>(
        1, static_cast<qint64>(std::ceil(static_cast<double>(minPixelSpacing) / m_timescale)));

    // "漂亮"时间档位（μs；static 只构造一次——本函数每帧被标尺与网格
    // 各调一次， QVector 局部变量曾是每帧两次堆分配）
    static const qint64 niceSteps[] = {
        10'000, 25'000, 50'000,                          // 10/25/50ms（U3：深放大档位）
        100'000, 250'000, 500'000,                       // 100ms/250ms/500ms
        1'000'000, 2'000'000, 5'000'000, 10'000'000,     // 1/2/5/10s
        30'000'000, 60'000'000,                          // 30s/60s
        300'000'000LL, 600'000'000LL,                    // 5min/10min
        1'800'000'000LL, 3'600'000'000LL                 // 30min/1h
    };
    constexpr int kNiceStepCount = sizeof(niceSteps) / sizeof(niceSteps[0]);

    // 选择第一个 >= stepByPixels 的漂亮档位；若都小于，则用最后一个
    qint64 step = niceSteps[kNiceStepCount - 1];
    for (int i = 0; i < kNiceStepCount; ++i) {
        if (niceSteps[i] >= stepByPixels) { step = niceSteps[i]; break; }
    }

    return step;
}

void BaseTimelineView::drawTimeRuler(QPainter* painter, const QRect& rect)
{
    /**
     * 函数说明：
     * - 绘制标尺背景，计算起止范围与时间步长（μs 漂亮档位）。
     * - 使用当前 timescale 与步长确定像素间距，避免文本重叠。
     */

    // 绘制标尺背景
    painter->setPen(m_timelineRulerColor);
    painter->setBrush(QBrush(m_timelineBgColor));
    painter->drawRect(-m_scrollOffset.x(), 0,
                     rect.width() + m_scrollOffset.x(),
                     contentTop());

    // 计算刻度间隔（μs 漂亮档位；2026-11-10 微秒原生）
    const qint64 stepUs = calculateTimeStepUs();

    // 计算起始/结束位置（以时刻为单位，规整到步长边界）
    qint64 startUs = pointToFrame(m_scrollOffset.x());
    startUs -= (startUs % stepUs);

    const int startX = frameToPoint(startUs);
    const int endX   = rect.width() + m_scrollOffset.x();

    // 绘制时间标记和文本（根据像素间距决定是否绘制文本）
    drawTimeMarkers(painter, startUs, startX, endX, stepUs);
}

void BaseTimelineView::drawTimeMarkers(QPainter* painter, qint64 startUs, int startMarker, int endMarker, qint64 stepUs)
{
    /**
     * 函数说明：
     * - 按时间步长（μs）绘制刻度线。
     * - 当像素间距不足最小间距时，仅绘制刻度线不绘制文本，避免重叠。
     * - 2026-11-10 性能/精度：整数 tick 序号步进（每 tick 一次乘法，
     *   消浮点累加的累积误差）；刻度 μs 值 = startUs + k*stepUs（精确
     *   均匀，不再经像素回算产生 ±1μs 抖动）。
     */

    // 计算每个刻度的像素间距（实例级 m_timescale，避免跨窗口共享状态）
    const int tickPixelStep = static_cast<int>(std::round(m_timescale * static_cast<double>(stepUs)));

    // 依据字体大小设定最小文本间距（hh:mm:ss:mmm 共 11 字符，需更宽空间）
    const int minLabelPixelSpacing = qMax(80, static_cast<int>(fontSize * 4.0));
    const bool canDrawText = tickPixelStep >= minLabelPixelSpacing;

    /**
     * 标尺带布局重排（2026-11-11 用户反馈：刻度线与时间码文字叠在一起）。
     * 旧布局 tick 线画满 textoffset(13px) 高的"文本带"——fontSize(25) 的
     * 数字字身约 18px 高，几乎占满 rulerHeight(30)，tick 线从字身顶一直
     * 穿到标尺底。重排为上下两段互不侵入：
     *   tick 短线贴标尺底 kRulerTickHeight(8px)；文本 baseline 在 tick 顶
     *   上方 3px（数字无下伸部，baseline 即字身底）→ 字身与线完全分离。
     */
    constexpr int kRulerTickHeight = 8;

    const double pxStep = m_timescale * static_cast<double>(stepUs);
    for (qint64 k = 0;; ++k) {
        const int xInt = static_cast<int>(static_cast<double>(startMarker) + static_cast<double>(k) * pxStep);
        if (xInt >= endMarker)
            break;
        const qint64 tickUs = startUs + k * stepUs;

        // 画刻度线（贴标尺底短线，不再伸进文字带）
        painter->drawLine(xInt - m_scrollOffset.x(),
                          contentTop() - kRulerTickHeight,
                          xInt - m_scrollOffset.x(),
                          contentTop());

        if (canDrawText) {
           // 文本格式化为 hh:mm:ss:mmm（时:分:秒:毫秒，段不足补零显示
           // ——用户需求：显示真实时间而非帧号）。μs→秒→时间码，复用
           // TimeCodeDefines 既有换算（多制式时间码，WATCHOUT 语义）。
           // P3（timeline-draw-zoom-review）：换算+fontMetrics 测量走
           // 缓存——同一 (tickUs, 制式) 的文本恒定，滚动帧零换算零测量；
           // 制式切换整体失效，超容量整体清空（标签有限重建便宜）。
            const int tcTypeInt = static_cast<int>(Model->getTimeCodeType());
            if (m_tickLabelTcType != tcTypeInt) {
                m_tickLabelCache.clear();
                m_tickLabelTcType = tcTypeInt;
            }
            QString text;
            int textW = 0;
            const auto found = m_tickLabelCache.find(tickUs);
            if (found != m_tickLabelCache.end()) {
                text = found->second.text;
                textW = found->second.width;
            } else {
                if (m_tickLabelCache.size() >= 1024)
                    m_tickLabelCache.clear();
                const auto tc = time_to_timecode_frame(
                    static_cast<double>(tickUs) / 1'000'000.0, Model->getTimeCodeType());
                text = timecode_frame_to_string(tc, Model->getTimeCodeType());
                textW = painter->fontMetrics().boundingRect(text).width();
                m_tickLabelCache.emplace(tickUs, TickLabel{text, textW});
            }

            // 将文本居中到刻度线：baseline = tick 顶上方 3px
            painter->drawText(xInt - textW / 2 - m_scrollOffset.x(),
                              contentTop() - kRulerTickHeight - 3, text);
        }
    }
}

void BaseTimelineView::drawPlayhead(QPainter* painter)
{
    // 绘制播放头三角形
    QPoint kite[5] = {
        QPoint(0,0),
        QPoint(-playheadwidth, -playheadCornerHeight),
        QPoint(-playheadwidth, -playheadheight),
        QPoint(playheadwidth, -playheadheight),
        QPoint(playheadwidth, -playheadCornerHeight)
    };

    // 播放头 x 与 itemRect/visualRect 同源（滚动条实时值）——m_scrollOffset
    // 是 scrollContentsBy 平移的缓存，极端时序下与滚动条值有偏差，会造成
    // 播放头竖线与 clip 内嵌 panel 游标线错位（2026-11-06 对齐修复）
    int playheadPos = frameToPoint(getModel()->getPlayheadPos())
                      - horizontalScrollBar()->value();
    
    // 移动播放头到正确位置
    for (QPoint &p : kite) {
        p.setX(p.x() + playheadPos);
        p.setY(p.y() + contentTop());
    }

    // 设置画笔和画刷颜色并绘制
    painter->setPen(m_timelinePlayheadColor);
    painter->setBrush(m_timelinePlayheadColor);
    painter->drawConvexPolygon(kite, 5);
    painter->drawLine(QPoint(playheadPos, contentTop()),
                     QPoint(playheadPos, viewport()->height()));
}

/**
 * 设置时间线背景色
 * @param QColor color 背景色
 */
void BaseTimelineView::setTimelineBgColor(const QColor& color) {
    m_timelineBgColor = color;
    applyStyleFromProperties();
    viewport()->update();
}
/**
 * 设置时间线分隔线颜色
 * @param QColor color 分隔线颜色
 */
void BaseTimelineView::setTimelineSeparatorColor(const QColor& color) {
    m_timelineSeparatorColor = color;
    applyStyleFromProperties();
    viewport()->update();
}
/**
 * 设置标尺颜色
 * @param QColor color 标尺颜色
 */
void BaseTimelineView::setTimelineRulerColor(const QColor& color) {
    m_timelineRulerColor = color;
    applyStyleFromProperties();
    viewport()->update();
}
/**
 * 设置播放头颜色
 * @param QColor color 播放头颜色
 */
void BaseTimelineView::setTimelinePlayheadColor(const QColor& color) {
    m_timelinePlayheadColor = color;
    applyStyleFromProperties();
    viewport()->update();
}
/**
 * 设置片段填充颜色
 * @param QColor color 片段填充颜色
 */
void BaseTimelineView::setClipFillColor(const QColor& color) {
    m_clipFillColor = color;
    applyStyleFromProperties();
    viewport()->update();
}
/**
 * 设置片段边框颜色
 * @param QColor color 片段边框颜色
 */
void BaseTimelineView::setClipBorderColor(const QColor& color) {
    m_clipBorderColor = color;
    applyStyleFromProperties();
    viewport()->update();
}
/**
 * 设置轨道选中颜色
 * @param QColor color 轨道选中颜色
 */
void BaseTimelineView::setTrackSelectedColor(const QColor& color) {
    m_trackSelectedColor = color;
    applyStyleFromProperties();
    viewport()->update();
}
/**
 * 样式变化事件处理，确保 QSS 生效后刷新颜色
 * @param QEvent* e 事件
 */
void BaseTimelineView::changeEvent(QEvent* e) {
    QAbstractItemView::changeEvent(e);
    if (e->type() == QEvent::StyleChange || e->type() == QEvent::PaletteChange) {
        applyStyleFromProperties();
        viewport()->update();
    }
}
/**
 * 从属性应用颜色到全局样式（兼容旧绘制逻辑和其他文件使用的全局色）
 */
void BaseTimelineView::applyStyleFromProperties() {
    // 更新旧代码使用的全局颜色（TimeLineStyle.h）
    bgColour            = m_timelineBgColor;
    seperatorColour     = m_timelineSeparatorColor;
    rulerColour         = m_timelineRulerColor;
    playheadColour      = m_timelinePlayheadColor;
    ClipColor           = m_clipFillColor;
    ClipBorderColour    = m_clipBorderColor;
    trackSelectedColour = m_trackSelectedColor;
    m_staticCacheDirty = true;
}

void BaseTimelineView::visibleTrackRange(int& firstRow, int& lastRow) const
{
    firstRow = 0;
    lastRow = -1;
    if (!model())
        return;
    const int count = model()->rowCount();
    if (count <= 0)
        return;

    // 2026-11-06 轨道展开：行高 per-row（展开行更高），前缀累加求可视行区间，
    // 禁止再用 bottomContent / trackHeight 均分行（展开行会导致错位）。
    const int scrollY = verticalScrollBar()->value();
    const int top = contentTop();
    const int bottomContent = scrollY + viewport()->height() - top - 1;
    if (bottomContent < 0)
        return;

    int y = 0;
    firstRow = -1;
    lastRow = -1;
    auto* tlModel = static_cast<BaseTimeLineModel*>(model());
    for (int row = 0; row < count; ++row) {
        const int h = tlModel->trackRowHeight(row);
        if (y + h > scrollY - top && firstRow < 0)
            firstRow = row; // 行底越过视口顶 = 首个可见行
        if (y > bottomContent)
            break;          // 行顶已越过视口底 = 后续全部不可见
        lastRow = row;
        y += h;
    }
    if (firstRow < 0)
        firstRow = 0;
    if (firstRow > lastRow)
        lastRow = -1;
}

void BaseTimelineView::drawTracks(QPainter* painter)
{
    if (!model() || !painter)
        return;

    int firstRow = 0;
    int lastRow = -1;
    visibleTrackRange(firstRow, lastRow);
    if (lastRow < firstRow)
        return;

    const int scrollX = this->scrollX(); // P7：统一访问器（滚动条真值）
    const int scrollY = this->scrollY();
    const int viewRight = scrollX + viewport()->width();
    // 2026-11-11 极限缩放加固：padFrames/过滤窗口 μs 域 qint64（缩到最小时
    // pointToFrame(2000px) ≈ 1.6e10 μs，int 截断曾使过滤窗口错乱）
    const qint64 padFrames = qMax<qint64>(1, pointToFrame(4));
    const qint64 frameLo = pointToFrame(qMax(0, scrollX)) - padFrames;
    const qint64 frameHi = pointToFrame(viewRight) + padFrames;
    const bool clipped = painter->hasClipping();
    const QRect clipBounds = clipped ? painter->clipBoundingRect().toAlignedRect() : QRect();
    const int top = contentTop();
    const AbstractClipModel* selectedClip = nullptr;
    if (selectionModel()) {
        const QModelIndex current = selectionModel()->currentIndex();
        // 【2026-11-27 选中残留修复】current 必须仍在选区内才画高亮——
        // clearSelection/Deselect 同步触发 selectionChanged 时 current 尚未
        // 清空，槽内脏区补绘把已取消选中的片段仍当 selectedClip 画加深
        //（随后 setCurrentIndex 只发 currentChanged 不再重绘 → 加深残留到
        // 下一次 selectionChanged）。绘制一律以选区为准："current 但未选中"
        // 视为无高亮。
        if (current.parent().isValid() && selectionModel()->isSelected(current))
            selectedClip = static_cast<AbstractClipModel*>(current.internalPointer());
        // 记录本趟实际用于绘制的选中态（selectionChanged 脏区补绘的"旧值"
        // 来源——全量重建/脏区补绘后保持一致，防止旧选中片段残留高亮）
        m_paintedCurrentIndex = current;
    }
    // 多选高亮集合（2026-11-27 分组选中联动）：selectedIndexes 全量快照，
    // 绘制判定与 selectionChanged 脏区"旧值"同源。
    m_paintedSelIdxs.clear();
    if (selectionModel()) {
        const QModelIndexList sel = selectionModel()->selectedIndexes();
        for (const QModelIndex& idx : sel)
            if (idx.parent().isValid())
                m_paintedSelIdxs.append(idx);
    }
    QList<int> clipRows;
    auto* tlModel = static_cast<BaseTimeLineModel*>(model());

    // 分组徽标数据源（2026-11-27 REAPER 式）：一次取全部分组成员 id 并集，
    // 片段循环内 O(1) 命中判定（避免逐片段跨 DLL 查询）。
    const QSet<QString> groupedIds = getModel()->groupedClipIds();

    for (int i = firstRow; i <= lastRow; ++i) {
        // 行顶 y 走前缀和（O(1)）；clip 本体高度恒 trackHeight
        const int trackTop = tlModel->trackRowY(i) + top - scrollY;
        if (clipped && (trackTop + trackHeight <= clipBounds.top() || trackTop >= clipBounds.bottom()))
            continue;

        const QModelIndex trackIndex = model()->index(i, 0);
        auto* track = static_cast<TrackData*>(trackIndex.internalPointer());
        if (!track)
            continue;
        clipRowsInFrameRange(track, frameLo, frameHi, clipRows);
        for (int clipRow : clipRows) {
            if (clipRow < 0 || clipRow >= track->clips.size())
                continue;
            AbstractClipModel* clip = track->clips.at(clipRow);
            if (!clip || (m_interactiveDrag && clip == m_dragClip))
                continue;

            const int startX = frameToPoint(clip->start());
            const int clipWidth = frameToPoint(clip->end() - clip->start() + 1);
            if (startX + clipWidth <= scrollX || startX >= viewRight)
                continue;
            const int paintWidth = qMax(clipWidth, 1);
            if (clipped && !QRect(startX - scrollX, trackTop, paintWidth, trackHeight).intersects(clipBounds))
                continue;

            // 与 clipContentBounds 同一套几何，避免再走 visualRect / parent()。
            m_clipContentRects[clip] = QRect(startX, trackTop + scrollY, paintWidth, trackHeight).adjusted(-4, -4, 124, 4);
            const QRect clipRect(startX - scrollX, trackTop + clipoffset, clipWidth, trackHeight - clipoffset * 2);
            // 高亮判定（2026-11-27 分组选中联动）：currentIndex 之外，多选
            // 集合内片段同样画选中态。【选中残留修复】判定 = current(仍在
            // 选区内) ∪ 选区集合——不再要求 size>1：Ctrl 摘出后仅剩 1 个
            // 选中片段时，它既非 current（已清）又不满足 size>1，在选区内
            // 却不亮（与选区不一致）。
            const bool highlighted =
                (clip == selectedClip) ||
                m_paintedSelIdxs.contains(
                    model()->index(clipRow, 0, trackIndex));
            clip->paint(painter, clipRect, highlighted);
            // 分组徽标（2026-11-27 REAPER 式）：组员片段左上角标识
            if (!groupedIds.isEmpty() && groupedIds.contains(clip->clipAnchor()))
                drawGroupBadge(painter, clipRect);
        }
    }
}

void BaseTimelineView::selectionChanged(const QItemSelection &selected, const QItemSelection &deselected)
{
    QAbstractItemView::selectionChanged(selected, deselected);

    /**
     * 【2026-11-15 性能修复】选中态只影响 currentIndex 那一个片段的绘制
     * （selected 高亮 + 菱形放大，见 drawTracks 的 selectedClip）。旧实现
     * 全页重建（m_staticCacheDirty + update()）——每次点击选中都整页重画。
     * 改为脏区补绘：旧选中片段 ∪ 新选中片段两块矩形，走 P7 同一管线
     *（repaintStaticCache 补缓存 + viewport 局部 update）。缓存不可用
     *（未建/置脏/尺寸失配）时回退全量，保证正确性。
     * 轨道行选中不涉及本视图像素（轨道高亮在左侧列表），不产生脏区。
     */
    const QModelIndex newCur = selectionModel() ? selectionModel()->currentIndex() : QModelIndex();
    const QModelIndex oldCur = m_paintedCurrentIndex;
    m_paintedCurrentIndex = newCur;

    if (!staticCacheReady()) {
        viewport()->update(); // 缓存未就绪：交由 ensureStaticCache 全量重建
        return;
    }

    QRegion dirty;
    auto addClipRect = [this, &dirty](const QModelIndex& idx) {
        if (!idx.isValid() || !idx.parent().isValid())
            return;
        auto* clip = static_cast<AbstractClipModel*>(idx.internalPointer());
        if (!clip)
            return;
        // 优先用上次绘制的实际矩形（含 ±4/右缘 44 补边）；查不到（从未
        // 入画，如屏外片段）按现几何现算——updateClipGeometry 同口径。
        const auto found = m_clipContentRects.find(clip);
        const QRect bounds = (found != m_clipContentRects.end())
                                 ? found->second
                                 : clipContentBounds(clip, idx.parent().row());
        dirty += bounds.translated(-scrollOffset());
    };
    // 多选脏区（2026-11-27 分组选中联动）：点成员 = 全组选中，一次变动
    // N 个片段的绘制态——旧选中集合 ∪ 新选中集合全量展开（旧/新 currentIndex
    // 冗余兜底：drawTracks 未跑过的首帧防漏）。
    QList<QPersistentModelIndex> nowSel;
    if (selectionModel()) {
        const QModelIndexList sel = selectionModel()->selectedIndexes();
        for (const QModelIndex& idx : sel)
            if (idx.parent().isValid())
                nowSel.append(idx);
    }
    addClipRect(oldCur);
    addClipRect(newCur);
    for (const QPersistentModelIndex& idx : m_paintedSelIdxs)
        addClipRect(idx);
    for (const QPersistentModelIndex& idx : nowSel)
        addClipRect(idx);
    m_paintedSelIdxs = nowSel;

    dirty &= viewport()->rect();
    if (dirty.isEmpty())
        return;
    repaintStaticCache(dirty);
    viewport()->update(dirty.boundingRect());
}

void BaseTimelineView::wheelEvent(QWheelEvent *event){
    /**
     * 函数说明：支持 Ctrl+滚轮进行缩放；否则进行水平滚动
     * - 2026-11-16 缩放语义：对数域加法步进（每步视觉倍率恒定 ×1.1），
     *   钳制到 [0.0, 1.0] 两端限制；钳住后多余滚动直接丢弃，回滚立即跟手
     * - 缩放锚点 = 鼠标位置下的时刻（setScaleAtPx）——鼠标指哪放大哪
     */
    if (event->modifiers() & Qt::ControlModifier) {
        const QPoint pos = event->position().toPoint();
        const double delta = event->angleDelta().y() / 120.0; // 标准滚轮步长（±1/格，快滚可为小数倍）

        // P5（timeline-draw-zoom-review）：60ms 窗口合并连续滚轮缩放——
        // 首事件立即应用并开窗（体感零延迟），窗口内后续事件只累计步数，
        // 到期一次 setScaleAtPx。大工程全页重建从每事件一次降为每 60ms
        // 一次；合成事件不进事件循环 → 定时器不触发，首事件直通（测试零干扰）。
        if (m_zoomCoalesceTimer && m_zoomCoalesceTimer->isActive()) {
            m_pendingSteps += delta; // 对数域加法步进：累计步数（可为小数）
            m_pendingZoomAnchorPx = pos.x();
        } else {
            // U6：像素锚点直传（消 μs 中间取整的连续缩放蠕动）
            // 2026-11-16 终版缩放语义（与合并回调同式）：ratio 对数域加法
            // 步进（每步视觉倍率恒定）+ 朴素两端钳制——钳住即丢弃
            // 多余输入，回滚立即从钳制值以恒定步长开始（无隐藏累积）。
            // 【2026-11-18 修】步长与合并回调统一 ×1.1——原直通 ×1.05
            // 合并 ×1.1，同一次手势首步与后续步视觉倍率不一致。
            const double step = qLn(1.1)
                / qLn(static_cast<double>(m_baseTimeScale) / m_minTimescale);
            currentScale = qBound(0.0, currentScale + delta * step, 1.0);
            setScaleAtPx(currentScale, pos.x());
            m_pendingSteps = 0.0;
            m_pendingZoomAnchorPx = pos.x();
            if (m_zoomCoalesceTimer)
                m_zoomCoalesceTimer->start();
        }
    } else {
        /**
         * @brief 非 Ctrl 情况下滚轮用于水平滚动
         * @details
         * 以滚动条为真值来源：通过设置 horizontalScrollBar()->setValue 驱动滚动，
         * 避免只改 m_scrollOffset 造成“视觉滚动了但滚动条没动/命中测试不一致”。
         * 步长自适应（2026-11-10）：固定 60px/格在深放大时（range 数万 px）
         * 体感"滚不动/拉不回来"——按内容宽/40 动态加速（约 40 格滚完全程）。
         * U2（timeline-draw-zoom-review）：触控板 pixelDelta 平滑滚动分支。
         * 高精度触控板事件携带像素级 pixelDelta，用 angleDelta×步长的离散
         * 换算会出现"一次手势跳一大格"的顿挫。pixelDelta 直接驱动滚动条
         * （与 QAbstractScrollArea 内建语义一致：value -= pixelDelta，内容
         * 跟手）；x 分量优先，纯纵向滑动映射到水平轴（时间轴主轴）。
         * 滚轮鼠标（pixelDelta 为空）保留原自适应步长路径。
         */
        QScrollBar* hb = horizontalScrollBar();
        const QPoint pd = event->pixelDelta();
        if (!pd.isNull()) {
            const int delta = pd.x() != 0 ? pd.x() : pd.y();
            const int newX = qBound(hb->minimum(), hb->value() - delta, hb->maximum());
            if (newX != hb->value()) {
                // 滚动条变化会进入 scrollContentsBy，在那里平移缓存。
                hb->setValue(newX);
            }
        } else {
            const int contentW = qMax(1, getTrackWdith() - viewport()->width());
            const int step = qMax(60, contentW / 40);
            const int deltaX = -event->angleDelta().y() * step / 120;

            const int oldX = hb->value();
            const int newX = qBound(hb->minimum(), oldX + deltaX, hb->maximum());

            if (newX != oldX) {
                // 滚动条变化会进入 scrollContentsBy，在那里平移缓存。
                hb->setValue(newX);
            }
        }
    }
    event->accept();
}

void BaseTimelineView::showClipProperty(const QModelIndex& index)
{
    //判断索引不为为片段时
    if(!index.isValid() || !index.parent().isValid()){
        return;
    }
    //获取片段
    AbstractClipModel* clip = static_cast<AbstractClipModel*>(index.internalPointer());
    if (!clip) return;
        //获取属性窗口
        clip->showPropertyWidget();
}

BaseTimeLineModel* BaseTimelineView::getModel() const
{
    return Model;
}

/**
 * @brief 检查文件是否可接受
 * @param QString filePath 文件路径
 * @return bool 是否可接受
 */
QString BaseTimelineView::isMimeAcceptable(const QMimeData *Mime) const
{
    if (!Mime)
        return {};
    // OSC 地址拖拽（OSCMessageListWidget 卡片 / DefaultTimeLineToolBar 控件
    // 拖出 application/x-osc-address）→ Control 片段。【2026-11-15 恢复】
    // 合并时误删此分支——发送端（startDrag）一直活着，消费端断线是回归。
    if (Mime->hasFormat(OscAddressMime::kMimeType))
        return QStringLiteral("Trigger"); // Control 更名 2026-12-07
    // 【2026-11-20 通道收口】媒体库拖拽产自有 mime（路径内嵌）；资源
    // 管理器直拖 urls 不再识别——媒体必须先入库。
    const QString filePath = MediaImportMime::decodePath(Mime);
    if (filePath.isEmpty())
        return {};
    QFileInfo fileInfo(filePath);
    const QString suffix = fileInfo.suffix().toLower();
    // 根据后缀判断文件类型
    if (VideoTypes.contains(suffix, Qt::CaseInsensitive)) {
        return "Video";
    }
    else if (AudioTypes.contains(suffix, Qt::CaseInsensitive)) {
        return "Audio";
    }
    else if (ImageTypes.contains(suffix, Qt::CaseInsensitive)) {
        return "Image";
    }
    else if (ControlTypes.contains(suffix, Qt::CaseInsensitive)) {
        return "Trigger"; // Control 更名 2026-12-07
    }
    else if (ArtnetTypes.contains(suffix, Qt::CaseInsensitive)) {
        // .dmx（Artnet 录制视频容器）→ Artnet 片段（2026-11-27 拖入修复：
        // 此表缺失时 dragMove 阶段即 ignore，drop/探针链根本不可达）
        return "Artnet";
    }
    return "";
}
