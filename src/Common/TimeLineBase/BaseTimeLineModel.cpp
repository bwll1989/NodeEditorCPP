#include "BaseTimeLineModel.h"
#include <QTimer>
#include <QUuid>
#include <algorithm>


BaseTimeLineModel::BaseTimeLineModel(QObject* parent) : QAbstractItemModel(parent), m_pluginLoader(nullptr)
{
      // 创建并初始化插件加载器
    m_pluginLoader = new BasePluginLoader(this);
    m_pluginLoader->loadPlugins();
}
// 获取播放头位置
qint64 BaseTimeLineModel::getPlayheadPos() const{
    return m_currentFrame;
}
// 设置播放头位置（μs）
void BaseTimeLineModel::onSetPlayheadPos(qint64 newPlayheadPos)
{
    m_currentFrame = newPlayheadPos;
    emit S_playheadMoved(newPlayheadPos);

}

QModelIndex BaseTimeLineModel::index(int row, int column, const QModelIndex &parent) const
{
    if (!hasIndex(row, column, parent)) {
        return QModelIndex();
    }

    if (!parent.isValid()) {
        // Track level
        if (row < m_tracks.size()) {
            return createIndex(row, column, m_tracks[row]);
        }
    } else {
        // Clip level
        TrackData* track = static_cast<TrackData*>(parent.internalPointer());
        if (track && row < track->clips.size()) {
            return createIndex(row, column, track->clips[row]);
        }
    }
    return QModelIndex();
}

QModelIndex BaseTimeLineModel::parent(const QModelIndex &child) const
{
    if (!child.isValid())
        return {};

    void* ptr = child.internalPointer();
    if (!ptr || isTrackPointer(ptr))
        return {};

    const auto it = m_clipLocation.find(static_cast<AbstractClipModel*>(ptr));
    if (it == m_clipLocation.end())
        return {};

    const int trackRow = it->second.trackRow;
    if (trackRow < 0 || trackRow >= m_tracks.size())
        return {};
    return createIndex(trackRow, 0, m_tracks[trackRow]);
}

int BaseTimeLineModel::rowCount(const QModelIndex &parent) const
{
    if (!parent.isValid())
        return m_tracks.size();

    void* ptr = parent.internalPointer();
    if (!isTrackPointer(ptr))
        return 0;
    return static_cast<TrackData*>(ptr)->clips.size();
}

int BaseTimeLineModel::columnCount(const QModelIndex &parent) const
{
    // 如果父索引无效，返回1
    Q_UNUSED(parent);
    return 1; // Only one column for both tracks and clips
}

QVariant BaseTimeLineModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid()) {
        switch (role) {
            case Qt::ToolTipRole:
                return QVariant::fromValue(tr("时长:%1").arg(m_lengthFrame));
            case TimelineLengthRole:
                return QVariant::fromValue(m_lengthFrame);
            case TimeCodeTypeRole:
                return QVariant::fromValue(getTimeCodeType());
            default:
                return QVariant();
        }
    }

    void* ptr = index.internalPointer();
    if (!ptr)
        return {};

    if (!isTrackPointer(ptr)) {
        AbstractClipModel* clip = static_cast<AbstractClipModel*>(ptr);
        if (!clip)
            return {};
        switch (role) {
            case Qt::ToolTipRole:
                // 【2026-11-20 人话化】原 "%1 to %2" 直接拼 μs 原值（如
                // "Video:40000 to 1204000"）不可读——改易读时间区间 + 时长。
                return QVariant::fromValue(tr("%1: %2 → %3（时长 %4）")
                    .arg(clip->type(),
                         QtTimeline::usToClockString(clip->start()),
                         QtTimeline::usToClockString(clip->end()),
                         QtTimeline::usToDurationString(clip->length())));
            //获取剪辑模型
            case TimelineRoles::ClipModelRole:
                return QVariant::fromValue(clip);
            //获取剪辑开始时间
            case TimelineRoles::ClipInRole:
                return QVariant::fromValue(clip->start());
            //获取剪辑结束时间
            case TimelineRoles::ClipOutRole:
                return QVariant::fromValue(clip->end());
            //获取剪辑长度
            case TimelineRoles::ClipLengthRole:
                return QVariant::fromValue(clip->length());
            //获取剪辑类型
            case TimelineRoles::ClipTypeRole:
                return QVariant::fromValue(clip->type());
            //获取剪辑是否显示小部件
            case TimelineRoles::ClipShowWidgetRole:
                return QVariant::fromValue(clip->isEmbedWidget());
            //获取剪辑是否可调整大小
            case TimelineRoles::ClipResizableRole:
                return QVariant::fromValue(clip->isResizable());
            //获取剪辑是否显示边框
            case TimelineRoles::ClipShowBorderRole:
                return QVariant::fromValue(clip->isShowBorder());
            //获取剪辑ID
            case TimelineRoles::ClipIdRole:
                return QVariant::fromValue(clip->id());
            case TimelineRoles::TimeCodeTypeRole:
                return QVariant::fromValue(clip->getTimeCodeType());
            case TimelineRoles::ClipColorRole:
                return clip->color();
            case TimelineRoles::ClipNoteRole:
                return clip->noteName();
            default:
                return clip->data(role);
        }
    } else {
        TrackData* track = static_cast<TrackData*>(ptr);
            switch (role){
            //获取轨道工具提示
            case Qt::ToolTipRole:
                return QVariant::fromValue(track->name);
            //获取轨道类型
            case TrackTypeRole:
                return QVariant::fromValue(TrackTypeString(track->type));
            //获取轨道名称
            case TrackNameRole:
                return QVariant::fromValue(track->name);
            //获取轨道模型
            case TrackModelRole:
                return QVariant::fromValue(track);
            //获取轨道剪辑数量
            case TrackClipsCountRole:
                return QVariant::fromValue(track->clips.size());
            //获取轨道剪辑列表
            case TrackClipsRole:
                return QVariant::fromValue(track->clips);
            //轨道音频静音/独奏（2026-11-25）：UI 镜像读（权威事实在
            // ms::Track；装载/回写同步见 QtTimelineModelAdapter）
            case TrackMuteRole:
                return QVariant::fromValue(track->mute);
            case TrackSoloRole:
                return QVariant::fromValue(track->solo);
            default:
                return QVariant();
        }
    }
    return QVariant();
}

// 设置数据
bool BaseTimeLineModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    //如果索引是时间轴本身
    if (!index.isValid()) {
        return false;
    }
    if (index.parent().isValid()){
        //如果索引是剪辑
        AbstractClipModel* clip = static_cast<AbstractClipModel*>(index.internalPointer());

        if (!clip)
            return false;

        switch (role) {
            // 设置剪辑开始时间
            //【μs 域 qint64 2026-11-18】start/end 是 μs 域 qint64（视图
            // handleMouseDrag 直传 qint64）——toInt() 在 >35.8min 时回绕
            //（同 359 行 onUpdateTimeLineLength 已修的同族雷）
            case TimelineRoles::ClipInRole: {
                clip->setStart(value.toLongLong());
                return true;
            }
            case TimelineRoles::ClipPosRole:{
                const qint64 newPos = value.toLongLong();
                const qint64 clipLength = clip->length();
                clip->setStart(newPos);
                clip->setEnd(newPos+clipLength);
                return true;
            }
            case TimelineRoles::ClipIdRole:{
                clip->setId(value.toInt());
                emit dataChanged(index, index, {TimelineRoles::ClipIdRole});
                return true;
            }
            // 设置剪辑是否显示小部件（AbstractClipModel::setEmbedWidget 不发信号，需要 Model 主动通知）
            case TimelineRoles::ClipShowWidgetRole: {
                const bool newShowWidget = value.toBool();
                clip->setEmbedWidget(newShowWidget);
                emit dataChanged(index, index, {TimelineRoles::ClipShowWidgetRole});
                return true;
            }
            // 设置剪辑是否可调整大小（AbstractClipModel::setResizable 不发信号，需要 Model 主动通知）
            case TimelineRoles::ClipResizableRole: {
                const bool newResizable = value.toBool();
                clip->setResizable(newResizable);
                emit dataChanged(index, index, {TimelineRoles::ClipResizableRole});
                return true;
            }
            // 设置剪辑结束时间（clip->setEnd 会触发 lengthChanged，Model 已监听并转为 dataChanged）
            case TimelineRoles::ClipOutRole: {
                const qint64 newEnd = value.toLongLong();
                clip->setEnd(newEnd);
                return true;
            }
            // 设置剪辑长度（clip->setEnd 会触发 lengthChanged，Model 已监听并转为 dataChanged）
            case TimelineRoles::ClipLengthRole: {
                const qint64 newLength = value.toLongLong();
                clip->setEnd(clip->start()+newLength);
                return true;
            }
            // 设置剪辑是否显示边框（AbstractClipModel::setShowBorder 不发信号，需要 Model 主动通知）
            case TimelineRoles::ClipShowBorderRole: {
                const bool newShowBorder = value.toBool();
                clip->setShowBorder(newShowBorder);
                emit dataChanged(index, index, {TimelineRoles::ClipShowBorderRole});
                return true;
            }
            // 设置时间码类型（使用 TimeCodeTypeRole 表达，避免误用 ClipTypeRole）
            case TimelineRoles::TimeCodeTypeRole: {
                const TimeCodeType type = static_cast<TimeCodeType>(value.toInt());
                clip->setTimeCodeType(type);
                emit dataChanged(index, index, {TimelineRoles::TimeCodeTypeRole});
                return true;
            }
            case TimelineRoles::ClipColorRole: {
                QColor color = value.value<QColor>();
                if (!color.isValid())
                    color = QColor(value.toString());
                clip->setColor(color);
                return true;
            }
            case TimelineRoles::ClipNoteRole:
                clip->setNoteName(value.toString());
                return true;
            default:
                return false;
        }

    }else{
        TrackData* track = static_cast<TrackData*>(index.internalPointer());
        if (!track)
            return false;
        switch (role){
            //设置轨道名称
            case TimelineRoles::TrackNameRole: {
                /**
                 * @brief 更新轨道名称
                 * @details
                 * TrackListView 使用 openPersistentEditor 创建持久编辑器。
                 * 若这里不发 dataChanged，编辑器可能一直显示创建时的旧文本，
                 * 导致“重新导入后顺序对但 TrackName 显示错误”。
                 */
                track->name = value.toString();
                emit dataChanged(index, index, {role});
                return true;
            }
            //轨道音频静音/独奏（2026-11-25）：写 TrackData UI 镜像 +
            // dataChanged 刷新轨道行（delegate 按钮态经 setEditorData 跟随）。
            //work_（ms::Track，场景下发权威事实）由 adapter 覆写 setData
            //补写 + sceneEdited 触发防抖下发——本基类无 work_ 访问权。
            case TimelineRoles::TrackMuteRole: {
                track->mute = value.toBool();
                emit dataChanged(index, index, {role});
                return true;
            }
            case TimelineRoles::TrackSoloRole: {
                track->solo = value.toBool();
                emit dataChanged(index, index, {role});
                return true;
            }
            default:
                return false;
        }

    }
}

// 获取支持的拖放操作
Qt::DropActions BaseTimeLineModel::supportedDropActions() const
{
    return Qt::MoveAction;
}

// ---- 轨道行几何（两视图同源同规则）------------------------------------------
// P4（timeline-draw-zoom-review）：前缀和缓存替代逐行累加——增删/移动/清空
// 置脏，查询时懒重建一次 O(n)，此后 trackRowY/totalTracksHeight/trackRowAt
// 均 O(1)。几十轨道无感，百级轨道长工程的全页重建/缩放从 O(n²) 行高求值
// 降为线性。
// 所有视图几何（绘制/命中/滚动）统一经由本组函数取行高与行顶 y，禁止再
// 直接写 row * trackHeight——左右对齐由"同一数据源"保证。
// 【2026-11-15】行高恒 = trackHeight（轨道折叠退役）；per-row 入口保留，
// 未来若引入可变行高（如轨道分组折叠回归）仍走此处。

int BaseTimeLineModel::trackRowHeight(int row) const
{
    Q_UNUSED(row); // 行高恒定，与行号无关
    return trackHeight;
}

void BaseTimeLineModel::ensureRowPrefix() const
{
    // P4：懒重建。行数一致且未置脏时直接复用（防漏置脏的 size 兜底）。
    if (!m_rowPrefixDirty
        && m_rowPrefixY.size() == static_cast<size_t>(m_tracks.size()) + 1)
        return;
    m_rowPrefixY.assign(static_cast<size_t>(m_tracks.size()) + 1, 0);
    for (int i = 0; i < m_tracks.size(); ++i)
        m_rowPrefixY[static_cast<size_t>(i) + 1] =
            m_rowPrefixY[static_cast<size_t>(i)] + trackRowHeight(i);
    m_rowPrefixDirty = false;
}

int BaseTimeLineModel::trackRowY(int row) const
{
    if (row <= 0 || m_tracks.isEmpty())
        return 0;
    ensureRowPrefix();
    // 原实现对 row 超界返回全部行之和，此处语义一致
    return m_rowPrefixY[static_cast<size_t>(qMin(row, m_tracks.size()))];
}

int BaseTimeLineModel::trackRowAt(int contentY) const
{
    if (contentY < 0 || m_tracks.isEmpty())
        return -1;
    ensureRowPrefix();
    for (int row = 0; row < m_tracks.size(); ++row) {
        if (contentY < m_rowPrefixY[static_cast<size_t>(row) + 1])
            return row;
    }
    return -1;
}

int BaseTimeLineModel::totalTracksHeight() const
{
    ensureRowPrefix();
    return m_rowPrefixY.empty() ? 0 : m_rowPrefixY.back();
}

// 获取项目标志
Qt::ItemFlags BaseTimeLineModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags flags = Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled | Qt::ItemIsSelectable | Qt::ItemIsEnabled;
    if (index.isValid() && !index.parent().isValid())
        flags |= Qt::ItemIsEditable;
    return flags; 
}


// 计算时间线长度
qint64 BaseTimeLineModel::onUpdateTimeLineLength()
{
    // qDebug()<<"onTimelineLengthChanged";
    // 2026-11-11 极限缩放崩溃根因：max 曾是 int——μs 域 clip->end() 超过
    // 35.8 分钟（2^31 μs）即整截断回绕（14.14e9 μs → 1.255e9 μs），时间轴
    // 长度随机变小 → 滚动 range/缩放锚点钳制/绘制过滤全部基于错误内容域。
    // （"μs 进 int 即雷"铁律；clip->end() 是 qint64）
    qint64 max = 0;
    for(const auto& track : m_tracks){
        for(const auto& clip : track->clips){
            max = qMax(max, clip->end());
        }
    }
    if(max!=m_lengthFrame){
        m_lengthFrame = max;
        emit S_LengthChanged(m_lengthFrame);

    }
    return m_lengthFrame;
}

void BaseTimeLineModel::onDeleteTrack(int trackIndex) {
    /**
     * @brief 删除轨道
     * @details
     * 旧实现的问题：
     * - 通过 createIndex(0,0,clip) 传给 onDeleteClip，parent 无效，导致 onDeleteClip 直接 return，片段不会被释放。
     * - 结果是删除轨道时 clip 内存泄漏，并且视图/选择状态也可能出现悬挂指针。
     *
     * 新实现策略：
     * - 删除轨道行时（beginRemoveRows/endRemoveRows）由父行移除负责通知视图；
     * - 在移除轨道前，直接释放该轨道拥有的所有 clip 对象，确保内存与指针安全。
     */

    if (trackIndex < 0 || trackIndex >= m_tracks.size()) {
        qDebug() << "Invalid track index";
        return;
    }

    beginRemoveRows(QModelIndex(), trackIndex, trackIndex);

    TrackData* track = m_tracks[trackIndex];
    if (track) {
        // 释放该轨道上的所有片段
        for (AbstractClipModel* clip : track->clips) {
            delete clip;
        }
        track->clips.clear();
    }

    // 从容器中移除轨道并释放轨道对象
    m_tracks.removeAt(trackIndex);
    invalidateRowPrefix(); // P4：行数变化，前缀和失效
    delete track;
    rebuildIndex();

    endRemoveRows();
}  
// 通过类型名创建轨道。【2026-11-15 轨道去类型化】type 允许空串 = 无类型
// 轨道（Add Track 单项入口），名称退回 "Track N"；type 非空保持旧行为
// （装载旧场景轨道仍带类型提示，兼容不受影响）
void BaseTimeLineModel::onAddTrack(const QString& type) {
    if (!m_pluginLoader) return;

    beginInsertRows(QModelIndex(), m_tracks.size(), m_tracks.size());
    auto track = new TrackData();
    track->type = type;
    track->name = type.isEmpty()
        ? QString("Track %1").arg(m_tracks.size())
        : type+" " + QString::number(m_tracks.size());
    m_tracks.push_back(std::move(track));
    invalidateRowPrefix(); // P4：行数变化，前缀和失效
    rebuildIndex();
    endInsertRows();
}

void BaseTimeLineModel::onMoveTrack(int sourceRow, int targetRow) {
    /**
     * @brief 移动轨道
     * @details
     * 使用 Qt 标准的 beginMoveRows/endMoveRows 通知视图更新，
     * 避免仅依赖自定义信号导致视图状态（选择、持久编辑器、滚动位置）不同步。
     */
    if (sourceRow < 0 || sourceRow >= m_tracks.size()) {
        return;
    }
    if (targetRow < 0 || targetRow >= m_tracks.size()) {
        return;
    }
    if (sourceRow == targetRow) {
        return;
    }

    // Qt 约定：当在同一 parent 内向下移动时，destinationRow 需要 +1（因为 source 行先被移除）
    const int destinationRow = (sourceRow < targetRow) ? (targetRow + 1) : targetRow;

    beginMoveRows(QModelIndex(), sourceRow, sourceRow, QModelIndex(), destinationRow);
    m_tracks.move(sourceRow, targetRow);
    invalidateRowPrefix(); // P4：行序变化，前缀和失效
    rebuildIndex();
    endMoveRows();


}

void BaseTimeLineModel::onAddClip(int trackIndex, qint64 startUs,
                                  const QString& type) {
    /**
     * @brief 在指定轨道添加片段
     * @details
     * 本次重构的核心目标是“让 Qt Model/View 的绑定回到标准路径”：
     * - 插入子项必须使用 beginInsertRows/endInsertRows 通知视图，而不是仅依赖自定义信号全局刷新。
     * - index/createIndex 的 row 必须是“片段行号”，旧代码用 trackIndex 作为 row 创建 clip 索引，会造成索引语义错误。
     * 【2026-11-15 轨道去类型化】片段类型优先取显式 type 参数（Add Item
     * 子菜单选择），空则回退轨道类型串 track->type（旧场景兼容）。
     */

    if (trackIndex < 0 || trackIndex >= m_tracks.size()) {
        qDebug() << "Invalid track index:" << trackIndex;
        return;
    }
    if (!getPluginLoader()) {
        qDebug() << "Plugin loader is not initialized";
        return;
    }

    TrackData* track = m_tracks[trackIndex];
    if (!track) {
        qDebug() << "Track pointer is null";
        return;
    }

    // 片段类型：显式参数优先，回退轨道类型串（去类型化轨道为空串时两者
    // 皆空 → createModelForType 必然落空，调用方应显式传类型）
    const QString clipType = !type.isEmpty() ? type : track->type;
    AbstractClipModel* newClip = getPluginLoader()->createModelForType(clipType, startUs);
    if (!newClip) {
        qDebug() << "Failed to create clip model";
        return;
    }

    newClip->setTimelineModel(this);
    newClip->setTimeCodeType(getTimeCodeType());

    watchClip(newClip);

    // 插入到 track->clips 的尾部
    const int insertRow = track->clips.size();
    const QModelIndex trackModelIndex = index(trackIndex, 0, QModelIndex());

    beginInsertRows(trackModelIndex, insertRow, insertRow);
    track->clips.push_back(newClip);
    rebuildIndex();
    endInsertRows();

    // 为新片段设置唯一 ID（使用标准 index(row,col,parent) 获取正确索引）
    const QModelIndex clipIndex = index(insertRow, 0, trackModelIndex);
    setData(clipIndex, QVariant::fromValue(m_clipNextId++), TimelineRoles::ClipIdRole);
    applyLengthChange(0, newClip->end());
}


void BaseTimeLineModel::onDeleteClip(QModelIndex clipIndex){
    if (!clipIndex.isValid() || !clipIndex.parent().isValid())
        return;

    // 获取轨道索引和轨道【越界防御 2026-11-20】行号全部先校验再进
    // beginRemoveRows——越界行号传给 Qt 视图信号是崩溃源（视图按区间
    // 反解子索引）。
    QModelIndex trackIndex = clipIndex.parent();
    if (trackIndex.row() < 0 || trackIndex.row() >= m_tracks.size())
        return;
    TrackData* track = m_tracks[trackIndex.row()];
    if (!track)
        return;
    if (clipIndex.row() < 0 || clipIndex.row() >= track->clips.size())
        return;

    // 开始删除行
    beginRemoveRows(trackIndex, clipIndex.row(), clipIndex.row());

    // 获取要删除的片段（行号已校验）
    AbstractClipModel* clip = track->clips[clipIndex.row()];
    // 从轨道中移除片段
    track->clips.erase(track->clips.begin() + clipIndex.row());
    m_clipLocation.erase(clip);
    // 【悬垂防御】几何通知待发队列若持有本 clip 裸指针，删除后地址
    // 复用会让 flush 对错误对象发 dataChanged——删除时同步移除
    m_pendingGeometryClips.removeAll(clip);
    delete clip;

    rebuildIndex();
    endRemoveRows();
    //更新时间线长度
    onUpdateTimeLineLength();
}

/**
 * @brief 通过 clip 指针反查其在模型中的索引
 * @param clip 片段指针
 * @return clip 对应的 QModelIndex；若未找到返回无效索引
 */
QModelIndex BaseTimeLineModel::indexForClip(AbstractClipModel* clip) const
{
    if (!clip)
        return {};

    const auto it = m_clipLocation.find(clip);
    if (it == m_clipLocation.end())
        return {};

    const int trackRow = it->second.trackRow;
    const int clipRow = it->second.clipRow;
    if (trackRow < 0 || trackRow >= m_tracks.size())
        return {};

    const QModelIndex trackIndex = index(trackRow, 0, QModelIndex());
    return index(clipRow, 0, trackIndex);
}

/**
 * @brief 查找片段所在的轨道
 * @param clip 要查找的片段指针
 * @return 返回包含该片段的轨道的智能指针，如果未找到则返回nullptr
 */
void BaseTimeLineModel::rebuildIndex()
{
    m_clipLocation.clear();
    m_trackSet.clear();
    for (int trackRow = 0; trackRow < m_tracks.size(); ++trackRow) {
        TrackData* track = m_tracks[trackRow];
        if (!track)
            continue;
        m_trackSet.insert(track);
        for (int clipRow = 0; clipRow < track->clips.size(); ++clipRow) {
            AbstractClipModel* clip = track->clips[clipRow];
            if (!clip)
                continue;
            m_clipLocation[clip] = ClipLocation{trackRow, clipRow, clip->end()};
        }
        rebuildTrackClipOrder(track);
    }
}

void BaseTimeLineModel::rebuildTrackClipOrder(TrackData* track)
{
    if (!track)
        return;
    track->clipsByStart.clear();
    track->maxClipSpan = 0;
    for (int row = 0; row < track->clips.size(); ++row) {
        AbstractClipModel* clip = track->clips[row];
        if (!clip)
            continue;
        track->clipsByStart.push_back(row);
        // 【2026-11-18 μs 截断修复】maxClipSpan/排序键 qint64——int 在
        // >35.8min 片段回绕为负（排序错乱→视口裁剪窗口失真）
        track->maxClipSpan = qMax(track->maxClipSpan, clip->end() - clip->start());
    }
    std::sort(track->clipsByStart.begin(), track->clipsByStart.end(), [track](int a, int b) {
        const qint64 sa = track->clips[a] ? track->clips[a]->start() : 0;
        const qint64 sb = track->clips[b] ? track->clips[b]->start() : 0;
        if (sa != sb)
            return sa < sb;
        return a < b;
    });
}

// ---------------------------------------------------------------------------
// 片段跨轨搬移（2026-11-15 跨轨拖拽）
// ---------------------------------------------------------------------------
// 结构化移动（beginMoveRows 跨 parent）：视图侧 QPersistentModelIndex（拖拽
// 中的 m_dragIndex）由 Qt 自动重映射到新轨道的子行——拖拽换轨的视觉跟随
// 零额外偏移逻辑（visualRect 按新索引即目标轨行矩形求值）。
// 行序 ≠ 时间序：clips 列表只是归属容器，时间序绘制由 clipsByStart 负责
// （rebuildIndex 内 rebuildTrackClipOrder 全轨重建）。拖拽中跨轨每次越过
// 边界触发一次；同轨（拖拽中逐事件的常态）为 no-op 快路径。
// ---------------------------------------------------------------------------
bool BaseTimeLineModel::moveClipToTrack(AbstractClipModel* clip,
                                        int targetTrackRow)
{
    if (!clip || targetTrackRow < 0 || targetTrackRow >= m_tracks.size())
        return false;

    const auto it = m_clipLocation.find(clip);
    if (it == m_clipLocation.end())
        return false;

    const int sourceTrackRow = it->second.trackRow;
    if (sourceTrackRow == targetTrackRow)
        return true; // 同轨：无事发生

    TrackData* srcTrack = m_tracks[sourceTrackRow];
    TrackData* dstTrack = m_tracks[targetTrackRow];
    if (!srcTrack || !dstTrack)
        return false;

    const int clipRow = it->second.clipRow;
    if (clipRow < 0 || clipRow >= (int)srcTrack->clips.size() ||
        srcTrack->clips[clipRow] != clip)
        return false; // 索引失真（防御：m_clipLocation 与 clips 列表失同步）

    const QModelIndex srcParent = index(sourceTrackRow, 0, QModelIndex());
    const QModelIndex dstParent = index(targetTrackRow, 0, QModelIndex());
    const int destRow = dstTrack->clips.size(); // 追加目标轨尾部（插入前行号）

    if (!beginMoveRows(srcParent, clipRow, clipRow, dstParent, destRow))
        return false;
    srcTrack->clips.erase(srcTrack->clips.begin() + clipRow);
    dstTrack->clips.push_back(clip);
    rebuildIndex();
    endMoveRows();

    // 原轨可能被搬空：总时长兜底重算（多数情况无变化，开销为一次 max 扫描）
    onUpdateTimeLineLength();
    onClipTrackChanged(clip, sourceTrackRow, targetTrackRow);
    return true;
}

void BaseTimeLineModel::beginInteractiveGeometryChange(AbstractClipModel* clip,
                                                        const QString& undoLabel)
{
    Q_UNUSED(undoLabel); // 撤销标签由宿主模型（adapter）override 消费
    if (!clip)
        return;
    if (!m_deferGeometryNotify)
        m_interactiveOriginalEnd = clip->end();
    m_interactiveClip = clip;
    m_deferGeometryNotify = true;
}

void BaseTimeLineModel::endInteractiveGeometryChange()
{
    AbstractClipModel* clip = m_interactiveClip;
    const qint64 originalEnd = m_interactiveOriginalEnd;
    m_interactiveClip = nullptr;
    m_deferGeometryNotify = false;
    if (!clip)
        return;

    const auto located = m_clipLocation.find(clip);
    if (located != m_clipLocation.end())
        located->second.end = clip->end();
    noteClipGeometryChanged(clip);
    applyLengthChange(originalEnd, clip->end());

    const QModelIndex idx = indexForClip(clip);
    if (idx.isValid()) {
        emit dataChanged(idx, idx, {
            TimelineRoles::ClipInRole,
            TimelineRoles::ClipOutRole,
            TimelineRoles::ClipPosRole,
            TimelineRoles::ClipLengthRole
        });
    }
}

void BaseTimeLineModel::syncInteractiveClipOrder()
{
    if (m_interactiveClip)
        noteClipGeometryChanged(m_interactiveClip);
}

void BaseTimeLineModel::watchClip(AbstractClipModel* clip)
{
    if (!clip)
        return;
    connect(clip, &AbstractClipModel::lengthChanged, this, [this, clip](int) {
        queueClipGeometryNotify(clip);
    });
    connect(clip, &AbstractClipModel::timelinePositionChanged, this, [this, clip](int) {
        queueClipGeometryNotify(clip);
    });
    connect(clip, &AbstractClipModel::appearanceChanged, this, [this, clip]() {
        if (m_clipLocation.find(clip) == m_clipLocation.end())
            return;
        const QModelIndex idx = indexForClip(clip);
        if (!idx.isValid())
            return;
        emit dataChanged(idx, idx, {TimelineRoles::ClipColorRole, TimelineRoles::ClipNoteRole});
    });
}

void BaseTimeLineModel::queueClipGeometryNotify(AbstractClipModel* clip)
{
    if (!clip || m_deferGeometryNotify)
        return;
    if (m_clipLocation.find(clip) == m_clipLocation.end())
        return;
    if (!m_pendingGeometryClips.contains(clip))
        m_pendingGeometryClips.append(clip);
    if (m_geometryNotifyQueued)
        return;
    m_geometryNotifyQueued = true;
    // setStart 和 setEnd 会连着发两个信号。等当前调用返回后合并成一次通知。
    QTimer::singleShot(0, this, [this] { flushClipGeometryNotify(); });
}

void BaseTimeLineModel::flushClipGeometryNotify()
{
    m_geometryNotifyQueued = false;
    const QList<AbstractClipModel*> clips = m_pendingGeometryClips;
    m_pendingGeometryClips.clear();
    for (AbstractClipModel* clip : clips) {
        const auto located = m_clipLocation.find(clip);
        if (located == m_clipLocation.end())
            continue;
        const qint64 oldEnd = located->second.end;
        const qint64 newEnd = clip->end();
        located->second.end = newEnd;
        noteClipGeometryChanged(clip);
        applyLengthChange(oldEnd, newEnd);
        const QModelIndex idx = indexForClip(clip);
        if (idx.isValid()) {
            emit dataChanged(idx, idx, {
                TimelineRoles::ClipInRole,
                TimelineRoles::ClipOutRole,
                TimelineRoles::ClipPosRole,
                TimelineRoles::ClipLengthRole
            });
        }
    }
}

void BaseTimeLineModel::applyLengthChange(qint64 oldEnd, qint64 newEnd)
{
    if (newEnd > m_lengthFrame) {
        m_lengthFrame = newEnd;
        emit S_LengthChanged(m_lengthFrame);
        return;
    }
    if (oldEnd >= m_lengthFrame && newEnd < m_lengthFrame)
        onUpdateTimeLineLength();
}

void BaseTimeLineModel::noteClipGeometryChanged(AbstractClipModel* clip)
{
    if (!clip)
        return;
    const auto it = m_clipLocation.find(clip);
    if (it == m_clipLocation.end())
        return;
    const int trackRow = it->second.trackRow;
    if (trackRow < 0 || trackRow >= m_tracks.size())
        return;
    rebuildTrackClipOrder(m_tracks[trackRow]);
}

bool BaseTimeLineModel::isTrackPointer(void* ptr) const
{
    return ptr && m_trackSet.find(static_cast<TrackData*>(ptr)) != m_trackSet.end();
}

void BaseTimeLineModel::setPluginLoader(BasePluginLoader* loader) {
    if (m_pluginLoader) {
        delete m_pluginLoader;
        m_pluginLoader = nullptr; // 【悬垂防御】删除后先置空再接管新指针
    }
    m_pluginLoader = loader;
    if (m_pluginLoader)
        m_pluginLoader->loadPlugins(); // 【空指针防御】null 注入只接管不加载
}

BasePluginLoader* BaseTimeLineModel::getPluginLoader() const {
    return m_pluginLoader;
}

// 在析构函数中清理
BaseTimeLineModel::~BaseTimeLineModel()
{
    /**
     * @brief 析构函数
     * @details
     * 当前数据结构使用裸指针（TrackData* / AbstractClipModel*），因此必须显式释放。
     * 旧代码仅 m_tracks.clear() 会导致轨道与片段全部泄漏。
     */
    m_clipLocation.clear();
    m_trackSet.clear();
    for (TrackData* track : m_tracks) {
        if (!track) continue;
        for (AbstractClipModel* clip : track->clips) {
            delete clip;
        }
        track->clips.clear();
        delete track;
    }
    m_tracks.clear();

    delete m_pluginLoader;
    m_pluginLoader = nullptr;
}

// ---------------------------------------------------------------------------
// 时间轴标记点（2026-12-07）：标尺命名书签（Jump 片段目标选择源）。
// 容器在本模型；增删改后 markersChanged（视图旗标重绘/面板下拉刷新）+
// onMarkersChanged 宿主钩子（适配器写回工作副本 ms::Timeline.markers +
// sceneEdited 进下发/undo 链）。setMarkers 为装载灌值路径（不触发钩子）。
// ---------------------------------------------------------------------------
QString BaseTimeLineModel::addMarker(qint64 timeUs, const QString& name)
{
    TimelineMarker m;
    m.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    // 默认名 = M+序号（跳过已占用号，防删除中途号复用引起的名字跳变）
    if (name.isEmpty()) {
        QSet<int> used;
        for (const auto& mk : m_markers) {
            const QString n = mk.name;
            if (n.startsWith(QLatin1Char('M'))) {
                bool ok = false;
                const int v = n.mid(1).toInt(&ok);
                if (ok) used.insert(v);
            }
        }
        int idx = 1;
        while (used.contains(idx)) ++idx;
        m.name = QStringLiteral("M%1").arg(idx);
    } else {
        m.name = name;
    }
    m.timeUs = std::max<qint64>(0, timeUs);
    m_markers.push_back(m);
    // 时间序稳定排序（旗标绘制/下拉列举从左到右自然阅读）
    std::sort(m_markers.begin(), m_markers.end(),
              [](const TimelineMarker& a, const TimelineMarker& b) {
                  return a.timeUs < b.timeUs;
              });
    emit markersChanged();
    onMarkersChanged();
    return m.id;
}

void BaseTimeLineModel::removeMarker(const QString& id)
{
    for (int i = 0; i < m_markers.size(); ++i) {
        if (m_markers[i].id == id) {
            m_markers.removeAt(i);
            emit markersChanged();
            onMarkersChanged();
            return;
        }
    }
}

void BaseTimeLineModel::moveMarker(const QString& id, qint64 timeUs)
{
    for (auto& mk : m_markers) {
        if (mk.id != id) continue;
        const qint64 clamped = std::max<qint64>(0, timeUs);
        if (mk.timeUs == clamped) return; // 幂等
        mk.timeUs = clamped;
        std::sort(m_markers.begin(), m_markers.end(),
                  [](const TimelineMarker& a, const TimelineMarker& b) {
                      return a.timeUs < b.timeUs;
                  });
        emit markersChanged();
        onMarkersChanged();
        return;
    }
}

void BaseTimeLineModel::setMarkers(const QList<TimelineMarker>& list)
{
    m_markers = list;
    std::sort(m_markers.begin(), m_markers.end(),
              [](const TimelineMarker& a, const TimelineMarker& b) {
                  return a.timeUs < b.timeUs;
              });
    emit markersChanged(); // 仅视图刷新；装载路径不回写（无 onMarkersChanged）
}


