#pragma once


#include <QtCore/QObject>

#include "NodeDataList.hpp"

#include <QtNodes/NodeDelegateModel>

#include <iostream>
#include <QtWidgets/QLineEdit>

#include <QSignalBlocker>
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include <QtCore/qglobal.h>
#include <QToolBox>
#include "TimelineEngine.h"
#include "TimeLineNodeWidget.hpp"
#include "TimeLineNodeModel.h"
#include "TimelineInterface.hpp"
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/SyncData.h"
#include "Common/DataTypes/Sync/SyncV1Bridge.h"
#include <memory>
#include <QElapsedTimer>
#include <QPointer>
#include "Common/Devices/TimestampGenerator/TimestampGenerator.hpp"
#include <cmath>
using namespace NodeDataTypes;
using namespace std;
using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
class QLineEdit;
class QPushButton;
/// The model dictates the number of inputs and outputs for the Node.
/// In this example it has no logic.
class TimeLineDataModel : public AbstractDelegateModel
{
    Q_OBJECT
    Q_PROPERTY(bool playing READ playing WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(bool looping READ looping WRITE setLooping NOTIFY loopingChanged)
    Q_PROPERTY(qint64 currentFrame READ currentFrame WRITE setCurrentFrame NOTIFY currentFrameChanged)

public:

    /**
     * 构造函数
     * - 初始化节点模型与界面
     * - 从工具栏提取所有动作，并将其对应的 QWidget 注册到 OSC 控制映射
     * 注意：registerOSCControl 只接受 QWidget*，需通过 widgetForAction 将 QAction 转换为控件
     */
    TimeLineDataModel(){        // 静态库中的资源必须显式初始化一次（前缀 :/tlnode/icons，与旧 QtTimeLine 的 :/icons 隔离）
        static bool s_tlnodeResourcesInitialized = false;
        if (!s_tlnodeResourcesInitialized) {
            Q_INIT_RESOURCE(tlnode_resources);
            s_tlnodeResourcesInitialized = true;
        }

        InPortCount =5;    ///< 0=PLAY 1=STOP 2=PAUSE 3=LOOP 4=SYNC（跟随源）
        OutPortCount=1;    ///< 0=SYNC 发布（本时间线作为图内时钟源）
        CaptionVisible=true;
        Caption="TimeLineNode";
        Resizable= false;
        WidgetEmbeddable=false;
        PortEditable=false;
        model = new TimeLineNodeModel(this);

        // ── SYNC 双角色 ──
        // 主机侧：时钟源发布状态（播放头位置 + 全局帧锚点，供下游解码节点跟随）
        m_syncPublisher = std::make_shared<SyncSharedState>(QStringLiteral("TimeLineNode"));
        // 【v2 桥接】v1 写入同步转写 v2 协议（快照 + Play/Stop/Locate 命令），
        // 通道经 SyncChannelRegistry 注册（sourceId 沿用 v1 标识"TimeLineNode"）。
        // 过渡脚手架：v1 源全部迁 v2 原生命令后随 SyncV1Bridge 一起删除。
        m_syncBridge = std::make_unique<NodeDataTypes::syncv2::SyncV1Bridge>(
            QStringLiteral("TimeLineNode"));

        // 从机侧：轮询同步源播放态并驱动播放头（时间线作为从机跟随外部时钟）
        m_syncWatcher = new QTimer(this);
        m_syncWatcher->setInterval(40);   // 25Hz 轮询，位置纠偏粒度 1 帧
        connect(m_syncWatcher, &QTimer::timeout, this, &TimeLineDataModel::onSyncWatchTick);
        m_syncWatcher->start();

        widget = new Nodes::TimelineInterface(model);
        if (model && model->getClock()) {
            m_currentFrame = model->getClock()->getCurrentFrame();
            m_looping = model->getClock()->isLooping();
        }

        {
            NodeDelegateModel::ExternalBinding b;
            b.member = "playing";
            AbstractDelegateModel::registerExternalBinding("/play", this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = "looping";
            AbstractDelegateModel::registerExternalBinding("/loop", this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = "currentFrame";
            AbstractDelegateModel::registerExternalBinding("/currentFrame", this, b);
        }
        // connect(widget->startButton, &QPushButton::clicked, this, &TimeLineDataModel::setIsPlaying);
    }

    ~TimeLineDataModel() override
    {
        // 沿事件退订先于成员析构（订阅闭包持 QPointer 兜底，此处卫生退订）
        if (m_syncSource && m_syncEdgeListenerId) {
            m_syncSource->removeEdgeListener(m_syncEdgeListenerId);
        }
        if (model) {
            model->onStopPlay();
        }
    }

    /**
     * 函数级注释：节点模型就绪回调
     * - GraphModel 已分配 NodeID 与 ParentAlias，可安全拼接 /dataflow/... 完整地址
     * - 同步设置 timeline 的 modelAlias，并让已加载的剪辑立刻完成控件注册与初始状态反馈
     */
    void afterModelReady() override {
        // 与 NodeDelegateModel::makeFullOscAddress 对齐：根层不插入空 parent 段
        // setModelAlias 会补前导 '/'，最终为 /dataflow/<nodeId> 或 /dataflow/<parent>/<nodeId>
        const QString parent = getParentAlias().trimmed();
        const QString alias = parent.isEmpty()
            ? QStringLiteral("dataflow/%1").arg(getNodeID())
            : QStringLiteral("dataflow/%1/%2").arg(parent).arg(getNodeID());
        model->setModelAlias(alias);

        auto* editor = widget ? widget->editorWidget() : nullptr;
        if (editor && editor->toolbar) {
            if (auto* tb = dynamic_cast<TimeLineNodeToolBar*>(editor->toolbar)) {
                tb->bindBus(getParentAlias(), getNodeID());
                connect(tb, &TimeLineNodeToolBar::setCurrentFrame, this, [this](qint64 frame) {
                    if (model && model->getClock()) {
                        model->getClock()->setCurrentFrame(frame);
                    }
                });
            }
        }

        GlobalEventBus::instance()->subscribe(makeFullOscAddress("/play"), this, SLOT(onGlobalEvent(GlobalEvent)));
        GlobalEventBus::instance()->subscribe(makeFullOscAddress("/stop"), this, SLOT(onGlobalEvent(GlobalEvent)));
        GlobalEventBus::instance()->subscribe(makeFullOscAddress("/pause"), this, SLOT(onGlobalEvent(GlobalEvent)));
        GlobalEventBus::instance()->subscribe(makeFullOscAddress("/loop"), this, SLOT(onGlobalEvent(GlobalEvent)));
        GlobalEventBus::instance()->subscribe(makeFullOscAddress("/currentFrame"), this, SLOT(onGlobalEvent(GlobalEvent)));

        if (model && model->getClock()) {
            connect(model->getClock(), &TimeLineNodeClock::timecodePlayingChanged, this, [this](bool isPlaying) {
                if (m_playing == isPlaying) {
                    return;
                }
                m_playing = isPlaying;
                emit playingChanged(m_playing);
                stateFeedBack("/stop", !m_playing);
                publishSyncState();   // 播放态变化即时发布（恢复/定格）
            });

            // 手动暂停收敛（修复 sync 幽灵广播）：clock onPause 只发 pausePlay
            // 不发 timecodePlayingChanged(false)，上面那个 connect 收不到暂停，
            // m_playing 残留 true → sync 持续广播 playing=true。
            // 幂等：syncFreezePause 路径先显式收敛，onPausePlay 内同步派发本 lambda
            // 时 m_playing 已=false 短路，不会重复发布。
            connect(model->getClock(), &TimeLineNodeClock::pausePlay, this, [this]() {
                if (!m_playing) {
                    return;
                }
                m_playing = false;
                emit playingChanged(m_playing);
                stateFeedBack("/stop", true);
                publishSyncState();   // 定格快照广播（playing=false + 当前帧）→ 从机 StopEdge 停机定格
            });

            connect(model->getClock(), &TimeLineNodeClock::loopingChanged, this, [this](bool isLooping) {
                if (m_looping == isLooping) {
                    return;
                }
                m_looping = isLooping;
                emit loopingChanged(m_looping);
                stateFeedBack("/loop", m_looping);
            });

            connect(model->getClock(), &TimeLineNodeClock::currentFrameChanged, this, [this](qint64 frame) {
                if (m_currentFrame == frame) {
                    return;
                }
                m_currentFrame = frame;
                emit currentFrameChanged(m_currentFrame);
                stateFeedBack("/currentFrame", m_currentFrame);
                publishSyncState();   // 主机发布：播放头心跳（tick/拖动/seek 均触发）
            });
        }

        stateFeedBack("/stop", !m_playing);

        for (TrackData* track : model->getTracks()) {
            if (!track) continue;
            for (TimeLineClipModel* clip : track->clips) {
                // 剪辑代理基类是本节点私有的 NodeClipDelegateModel（继承静态副本
                // TimeLineClipModel），不能用 BaseClass.dll 的 AbstractClipModel
                if (auto* delegate = dynamic_cast<NodeClipDelegateModel*>(clip)) {
                    delegate->onModelReady();
                }
            }
        }
    }

    bool playing() const { return m_playing; }
    void setPlaying(bool playing) {
        if (m_playing == playing) {
            return;
        }
        if (!model) {
            return;
        }
        if (playing) {
            model->onStartPlay();
        } else {
            model->onStopPlay();
        }
    }

    bool looping() const { return m_looping; }
    void setLooping(bool looping) {
        if (m_looping == looping) {
            return;
        }
        if (!model) {
            return;
        }
        model->onSetLoop(looping);
    }

    qint64 currentFrame() const { return m_currentFrame; }
    void setCurrentFrame(qint64 frame) {
        if (m_currentFrame == frame) {
            return;
        }
        if (!model || !model->getClock()) {
            return;
        }
        model->getClock()->setCurrentFrame(frame);
    }

public:
    QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
    {
       ;
        switch (portType) {
            case PortType::In:
                switch(portIndex) {
                    case 0: return "PLAY";
                        case 1: return "STOP";
                        case 2: return "PAUSE";
                        case 3: return "LOOP";
                        case 4: return "SYNC";
                }
            case PortType::Out:
                return "SYNC";
            default:
                break;
        }
        return "";
    }

public:

    NodeDataType dataType(PortType portType, PortIndex portIndex) const override
    {
        switch (portType) {
            case PortType::In:
                return (portIndex == 4) ? SyncData().type() : VariableData().type();
            case PortType::Out:
                return SyncData().type();   ///< Out 0 = SYNC 发布（时钟源）
            case PortType::None:
                break;
            default:
                break;
        }

        return VariableData().type();
    }

    std::shared_ptr<NodeData> outData(PortIndex const portIndex) override
    {
        Q_UNUSED(portIndex)
        // SYNC 发布端口：输出共享同步状态句柄（时间线作为图内时钟源）
        return std::make_shared<SyncData>(m_syncPublisher);
    }
    void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override{
        // SYNC 输入：绑定从机跟随源（断开时清空，回到本地时钟）
        if (portIndex == 4) {
            auto sd = (data != nullptr) ? std::dynamic_pointer_cast<SyncData>(data) : nullptr;
            auto* newSource = sd ? sd->getSharedState().get() : nullptr;
            // 拔线（协议 v3）：原地定格零 seek——仅跟随态在播先停机
            // （syncFreezePause：推进停、播放头原地，构造性零跳变；A' 拉齐
            // 退役）；本地接管态（m_syncFollowing=false，源停后用户手动走带
            // 中）拔线不打断——拽停/拽位均违背协议「本地接管态落回本地
            // 时钟」。**先停机后清源**（拔线拍旧句柄尚在）；换线场景先停
            // 后随，StartEdge（事件/轮询）自动重锚。
            if (qEnvironmentVariableIsSet("MS_SYNC_FOLLOW_DBG")) {
                std::fprintf(stderr,
                             "[sync-in] port4 unbind: newSource=%s had=%d follow=%d play=%d -> %s\n",
                             newSource ? "yes" : "null", m_syncSource ? 1 : 0,
                             (int)m_syncFollowing, (int)m_playing,
                             (!newSource && m_syncSource && m_playing && m_syncFollowing) ? "FREEZE" : "pass");
                std::fflush(stderr);
            }
            if (!newSource && m_syncSource && m_playing && m_syncFollowing) {
                syncFreezePause();
            }
            // 沿事件订阅随源句柄切换（退订旧源→订阅新源；write 线程回调
            // 只排队，QPointer 守卫接收者，GUI 线程落地 onSyncEdgeEvent）
            if (m_syncSource && m_syncEdgeListenerId) {
                m_syncSource->removeEdgeListener(m_syncEdgeListenerId);
            }
            m_syncEdgeListenerId = 0;
            m_syncSource = sd ? sd->getSharedState() : nullptr;
            if (m_syncSource) {
                QPointer<TimeLineDataModel> guard(this);
                m_syncEdgeListenerId = m_syncSource->addEdgeListener(
                    [guard](const NodeDataTypes::SyncEdgeEvent& ev) {
                        if (!guard) return;   // 节点已亡（分发悬垂兜底）
                        QMetaObject::invokeMethod(guard, [guard, ev]() {
                            guard->onSyncEdgeEvent(ev);
                        }, Qt::QueuedConnection);
                    });
            }
            m_syncFollowing = false;
            m_syncGuard.reset();  // 重置跟随守卫，防旧源心跳基线把新源首拍误判为失联
            return;
        }
        if (data== nullptr){
            return;
        }
        if (auto textData = std::dynamic_pointer_cast<VariableData>(data)) {
            bool b = textData->asBool();
            switch (portIndex) {
            case 0: // PLAY
                setPlaying(b);
                break;
            case 1: // STOP
                if (b) setPlaying(false);
                break;
            case 2: // PAUSE
                if (b && model) model->onPausePlay();
                break;
            case 3: // LOOP
                setLooping(b);
                break;
            }
        }
        Q_EMIT dataUpdated(portIndex);
    }


    QJsonObject save() const override
    {
        QJsonObject modelJson1=model->save();
        QJsonObject modelJson  = NodeDelegateModel::save();
        modelJson["values"]=modelJson1;
        
        // Save properties if needed, though model->save() might cover internal state.
        // Assuming model->save() covers timeline state.
        // We should save looping state if not covered by model->save().
        // Based on previous code, it only saved "values" -> model->save().
        
        return modelJson;
    }

    void load(const QJsonObject &p) override
    {
        QJsonValue v = p["values"];
        if (!v.isUndefined()&&v.isObject()) {
            model->load(v.toObject());
        }
        // Sync local state from model after load?
        // Loop state might be in model.
    }
    QWidget *embeddedWidget() override{

        return widget;
    }

// signals:
//     void isPlayingChanged(bool playing);
//     void isLoopingChanged(bool looping);

private slots:
    void onGlobalEvent(const GlobalEvent& ev) {
        if (ev.kind != GlobalEventKind::Command) {
            return;
        }

        const QString addrPlay = makeFullOscAddress("/play");
        const QString addrStop = makeFullOscAddress("/stop");
        const QString addrPause = makeFullOscAddress("/pause");
        const QString addrLoop = makeFullOscAddress("/loop");
        const QString addrFrame = makeFullOscAddress("/currentFrame");

        if (ev.address == addrPlay) {
            const bool wantPlay = !ev.payload.isValid() || ev.payload.toBool();
            setPlaying(wantPlay);
            return;
        }
        if (ev.address == addrStop) {
            const bool wantStop = !ev.payload.isValid() || ev.payload.toBool();
            if (wantStop) {
                setPlaying(false);
            }
            return;
        }
        if (ev.address == addrPause) {
            const bool wantPause = !ev.payload.isValid() || ev.payload.toBool();
            if (wantPause && model) {
                model->onPausePlay();
            }
            return;
        }
        if (ev.address == addrLoop) {
            setLooping(ev.payload.toBool());
            return;
        }
        if (ev.address == addrFrame) {
            setCurrentFrame(ev.payload.toLongLong());
            return;
        }
    }

    /**
     * 函数级注释：主机发布——把时间线播放头写入共享同步状态
     * currentFrameChanged（tick/拖动/seek）与播放态变化时调用；
     * 位置=当前帧/帧率，锚点=写入时刻的全局帧计数，跟随端按全局时钟外推。
     */
    void publishSyncState() {
        if (!m_syncPublisher || !model || !model->getClock()) {
            return;
        }
        const double fps = model->getClock()->getFrameRate();
        if (fps <= 0.0) {
            return;
        }
        const double sec = double(m_currentFrame) / fps;
        m_syncPublisher->write(sec,
                               TimestampGenerator::getInstance()->getCurrentFrameCount(),
                               m_playing);
        // 【v2 桥接】v1 快照同步转写 v2 通道（桥内沿推断：Play/Stop/Locate）
        if (m_syncBridge) {
            m_syncBridge->publish(sec,
                                  TimestampGenerator::getInstance()
                                      ? TimestampGenerator::getInstance()->getCurrentFrameCount()
                                      : 0,
                                  m_playing);
        }
    }

    /**
     * 函数级注释：sync 驱动停机（X 方案定格语义，2026-12-09 复测修复）
     * 停止沿/失联/断线统一入口——**不走 onStopPlay**（其本地 stop 语义
     * 归零回起点 TimeLineNodeClock::onStop 内 m_currentFrame=0，违背
     * 「定格不跳转」，复测实锤「sync 停止后跳回 0 点」根因）；改用
     * onPausePlay 冻结推进（播放头原地）。Internal 时钟下 pausePlay 信号
     * 先经构造函数里的手动暂停收敛 lambda 收口 m_playing（单次发布，此处
     * if(m_playing) 随即短路）；下方显式收敛是外部时钟源等 onPause 不发
     * 信号场合的兜底——两处不可互删。
     */
    void syncFreezePause() {
        if (!model) {
            return;
        }
        model->onPausePlay();          // 定格：推进停、播放头原地（不归零）
        if (m_playing) {
            m_playing = false;
            emit playingChanged(false);
            stateFeedBack("/stop", true);
            publishSyncState();        // 定格快照广播（playing=false + 定格帧）
        }
    }

    /**
     * 函数级注释：停止/失联定格语义（X 方案，2026-12-08 owner 拍板）
     * 停止沿/失联时【定格在停机时刻的当前位置，不 seek 不跳回】——检测窗
     * 内多走量 ≤kSyncFailDetectMs(200ms) 为协议声明误差；恢复播放沿由
     * StartEdge 重锚到源位置（误差瞬间归零不累积）。多从机定格点一致性
     * 由统一采样窗 + 网格相位对齐保证（SyncData.h syncGridNextDelayMs）。
     */

private slots:
    /**
     * 函数级注释：【协议 v3】沿事件落地（write 线程 QueuedConnection 排队
     * 至此，GUI 线程）——沿主路，轮询 onSyncWatchTick 降级为兜底：
     * - 起播沿：EOF 待命守卫（源位超时间线时长且非循环时不起播，回退沿
     *   基准每拍重试）→ 定格点直接续播（起播无 seek，零跳变）；
     * - 停止沿：原地定格零 seek（v3：A' 拉齐退役——播放头不动=构造性
     *   零跳变，跨端定格互差=各端跟随残差 ±半帧物理下限）；
     * 双通道去重：沿基准 m_syncGuard.lastPlaying 与轮询共享——事件先到
     * =权威沿（处理后翻转基准，轮询同沿自动去重）；轮询先到=事件到时
     * 基准已翻转，幂等跳过。
     */
    void onSyncEdgeEvent(NodeDataTypes::SyncEdgeEvent ev) {
        if (!m_syncSource || !model || !model->getClock()) {
            return;
        }
        if (!m_syncWatchClock.isValid()) {
            m_syncWatchClock.start();
        }
        const bool start =
            (ev.kind == NodeDataTypes::SyncEdgeEvent::Kind::Started);
        if (m_syncGuard.lastPlaying == start) {
            return;   // 已被轮询处理（双通道幂等去重）
        }
        m_syncGuard.tracking    = true;
        m_syncGuard.lastPlaying = start;
        m_syncGuard.lastVersion   = ev.version;   // 心跳基线同步（防静默窗误判）
        m_syncGuard.lastVersionMs = m_syncWatchClock.elapsed();
        if (start) {
            auto* clock = model->getClock();
            const double fps0 = clock->getFrameRate();
            const qint64 maxFrames0 = clock->getMaxFrames();
            if (!m_looping && maxFrames0 > 0 && fps0 > 0.0
                    && ev.positionSec * fps0 >= double(maxFrames0)) {
                // 源位置已超出时间线时长：沿被拒，回退沿基准（轮询每拍
                // 重试），定格待命
                m_syncGuard.lastPlaying = false;
                m_syncFollowing = false;
                return;
            }
            m_syncFollowing = true;   // 源播放沿=无条件重新接管
            setPlaying(true);
        } else {
            syncFreezePause();
            m_syncFollowing = false;
        }
    }

    /**
     * 函数级注释：从机跟随——按 SyncData 协议 v3 轮询同步源（沿事件主路的
     * 轮询兜底）并驱动时间线播放头
     * 走 SyncFollowGuard 沿转译：
     * - 失联（version 静默 >160ms / active=false）→ 跟随中立即 pause，
     *   定格当前位置（不跳回；本地接管态不打断）；
     * - 显式停止沿（playing true→false）→ 立即 pause，定格当前位置；
     * - 播放沿（false→true / 失联恢复 / 首见连接即播放）→ 恢复即同步自动起播
     *   （源位置已超出时间线时长且非循环时不起播，定格待命：回退沿基准每拍
     *   重试，避免"起播→tick 到末尾停止→又起播"的闪烁循环）；
     * - 稳态：接管象限——源态与本地态不一致 = 本地用户意志优先（不拽不拖）；
     *   播放跟随中按源期望位置纠偏（差 > 1 帧时 setCurrentFrame，本地 Internal
     *   tick 继续推进填充帧间空隙，外部驱动为主、本地 tick 为辅）。
     */
    void onSyncWatchTick() {
        // 网格相位校正（先于采样处理）：把下次触发对齐到墙钟 40ms 公共
        // 网格——多从机同拍发现停止/失联，定格点互差 <5ms（协议头误差预算）
        m_syncWatcher->setInterval(static_cast<int>(syncGridNextDelayMs(
            kSyncSampleBudgetMs, QDateTime::currentMSecsSinceEpoch())));
        if (!m_syncSource || !model || !model->getClock()) {
            return;
        }
        if (!m_syncWatchClock.isValid()) {
            m_syncWatchClock.start();
        }
        const SyncState snap = m_syncSource->read();
        auto* clock = model->getClock();
        // 协议 v3：沿主路=沿事件推送（onSyncEdgeEvent），本 tick 降级为
        // 兜底（沿基准 m_syncGuard.lastPlaying 共享 → 事件先到则同沿去重）
        switch (m_syncGuard.feed(snap, m_syncWatchClock.elapsed())) {
        case SyncFollowGuard::Event::Lost:
            // 失联：仅跟随态停机（本地接管态=用户手动走带，不打断）；
            // 原地定格零 seek（v3：A' 拉齐退役；检测窗内多走量 ≤200ms
            // 为协议声明误差）
            if (m_syncFollowing && m_playing) {
                syncFreezePause();
            }
            m_syncFollowing = false;
            return;
        case SyncFollowGuard::Event::StopEdge:
            // 显式停止沿（轮询兜底）：原地定格零 seek（v3 语义，与事件
            // 路径幂等）
            syncFreezePause();
            m_syncFollowing = false;
            return;
        case SyncFollowGuard::Event::StartEdge: {
            const double fps0 = clock->getFrameRate();
            const qint64 maxFrames0 = clock->getMaxFrames();
            if (!m_looping && maxFrames0 > 0 && fps0 > 0.0
                    && m_syncSource->expectedNowSec() * fps0 >= double(maxFrames0)) {
                // 源位置已超出时间线时长：不起播，定格在末尾待命（非跟随态）
                m_syncGuard.rewindLastPlaying();
                m_syncFollowing = false;
                return;
            }
            // 起播无 seek：定格点直接续播（v3 沿事件推送下与源位差≈0，
            // 恢复零跳变）；稳态纠偏目标=裸源外推（同下方口径），本地
            // 接管拖动后的重锚由稳态 chase（差>1 帧硬拉）完成
            m_syncFollowing = true;   // 源播放沿=无条件重新接管
            setPlaying(true);
            return;
        }
        case SyncFollowGuard::Event::None:
        default:
            break;
        }
        // 稳态接管象限：源态与本地态不一致 = 本地用户意志优先（不拽不拖）；
        // 从机重新播放后由下方纠偏 chase 拉平暂停期累计偏差（源是主）
        if (snap.playing != m_playing) {
            return;
        }
        // 位置跟随（仅源在播 + 从机在跟：用户暂停点不被外部源拖走）
        if (!snap.playing || !m_playing) {
            return;
        }
        const double fps = clock->getFrameRate();
        if (fps <= 0.0) {
            return;
        }
        // 纠偏目标=裸源外推（v3：+40ms 相位随 A' 锚整体退役——沿事件
        // 推送后恢复沿定格续播无锚差，从机显示相位恒=源）
        qint64 targetFrame = qint64(std::round(
            m_syncSource->expectedNowSec() * fps));
        const qint64 maxFrames = clock->getMaxFrames();
        if (maxFrames > 0) {
            if (targetFrame > maxFrames) {
                targetFrame = m_looping ? (targetFrame % (maxFrames + 1)) : maxFrames;
            }
        }
        if (targetFrame < 0) {
            targetFrame = 0;
        }
        if (std::abs(targetFrame - clock->getCurrentFrame()) > 1) {
            clock->setCurrentFrame(targetFrame);
        }
    }

private:
    TimeLineNodeModel* model;
    Nodes::TimelineInterface* widget;
    bool m_playing = false;
    bool m_looping = false;
    qint64 m_currentFrame = 0;

    // ---- 节点间同步（SyncData 体系）----
    std::shared_ptr<SyncSharedState> m_syncPublisher;  ///< 主机：发布时间线播放头
    std::unique_ptr<NodeDataTypes::syncv2::SyncV1Bridge> m_syncBridge; ///< 【v2 过渡桥】v1 写入转写 v2 通道（迁 v2 原生后删除）
    std::shared_ptr<SyncSharedState> m_syncSource;     ///< 从机：外部同步源句柄
    QTimer* m_syncWatcher = nullptr;                   ///< 源轮询（v3 降级为兜底）
    quint64 m_syncEdgeListenerId = 0;                  ///< 【v3】沿事件订阅 id（0=未订阅）
    SyncFollowGuard m_syncGuard;                       ///< 协议 v3 沿转译/失联守卫（仅 GUI 线程访问）
    QElapsedTimer m_syncWatchClock;                    ///< 心跳静默计时基线（单调毫秒）
    bool m_syncFollowing = false;                      ///< 源跟随态（watcher 沿权威翻转）：true=位置口径来自源；false=本地接管自主
    // unordered_map<unsigned int, QVariant> in_dictionary;
    // unordered_map<unsigned int, QVariant> out_dictionary;
    // QString value;

signals:
    void playingChanged(bool playing);
    void loopingChanged(bool looping);
    void currentFrameChanged(qint64 frame);

};
