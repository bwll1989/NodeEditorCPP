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
#include "Common/DataTypes/Sync/SyncFollowerAdapter.h"
#include "Common/DataTypes/Sync/SyncChannelRegistry.h"
#include <QElapsedTimer>
#include <QPointer>
#include <memory>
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
        // 【v2 桥】已下沉至 DataTypes SyncSharedState::write 咽喉点自动转写
        //（SyncAutoBridge），源侧零改动；此处无需显式桥。

        // 从机侧：【v2 Clocked 伺服从机】订阅外部同步源通道，决策（命令去重/
        // 失联守卫/伺服律）全在 SyncFollowerBase，本节点只装配四命令动作。
        m_follower = std::make_unique<NodeDataTypes::syncv2::SyncFollowerAdapter>(
            NodeDataTypes::syncv2::SyncFollowerBase::Mode::Clocked);
        m_follower->onPlay([this](const NodeDataTypes::syncv2::SyncCommand& cmd) {
                return applySyncPlay(cmd);
            })
            .onStop([this](const NodeDataTypes::syncv2::SyncCommand& cmd) {
                applySyncStop(cmd);
            })
            .onLocate([this](const NodeDataTypes::syncv2::SyncCommand& cmd) {
                applySyncLocate(cmd);
            })
            .onCorrection([this](double errSec, NodeDataTypes::syncv2::SyncFollowerBase::Correct how) {
                applySyncCorrection(errSec, how);
            })
            .domainFn([this]() -> NodeDataTypes::syncv2::DomainMap {
                NodeDataTypes::syncv2::DomainMap dm;
                dm.framesPerSec = (model && model->getClock())
                    ? model->getClock()->getFrameRate() : 25.0;
                dm.periodSec  = 0.0;
                dm.latencySec = 0.0;
                return dm;
            });

        // 【v2 resolve 落空重试拍】源 v1 快照未 write 过时 SyncAutoBridge 尚未
        // 建通道（通道只在 write/setActive/析构咽喉点 ensure）——连线事件拍
        // resolve 落空不能锁死：本 timer 40ms 重试，源首写后收敛即停。
        //（Curve×3 源构造期 publishOutputs 首写有保底不触发；TimeLineNode
        // 源构造后零 write，窗口真实存在。）
        m_syncRetryTimer = new QTimer(this);
        m_syncRetryTimer->setInterval(40);
        connect(m_syncRetryTimer, &QTimer::timeout,
                this, &TimeLineDataModel::retrySyncAttach);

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
        // v2 从机退订先于成员析构（通道连接先于 follower 释放）；重试拍先停
        if (m_syncRetryTimer) {
            m_syncRetryTimer->stop();
        }
        if (m_follower) {
            m_follower->detach();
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
                // 【v2 Clocked】引擎积分位上报：committed 与面板读数同源推进。
                // 跟随中只前进（倒退=协议违约不上报，半帧舍入浮点噪声一并
                // 挡在边界外）；接管态（!isFollowing）用户本地 seek 任意方向合法。
                if (m_follower && model && model->getClock()) {
                    const double fps = model->getClock()->getFrameRate();
                    if (fps > 0.0) {
                        const double sec = double(frame) / fps;
                        if (!m_follower->isFollowing()
                                || sec >= m_follower->committedSec()) {
                            m_follower->reportEnginePosition(sec);
                        }
                    }
                }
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
        // 【v2 接管语义】本地走带入口（PLAY 端口/OSC /play、stop）：用户意志
        // 优先——本地起播脱离跟随（命令消费暂停但水位照常推进，源恢复 Play
        // 沿自动重新跟随）；本地停→回归跟随（下拍伪命令转译首见再同步）。
        // sync 命令路径（applySyncPlay）经 m_syncCmdGuard 守卫抑制。
        if (m_follower && !m_syncCmdGuard) {
            if (playing) {
                m_follower->suspendFollowing();
            } else {
                m_follower->resumeFollowing();
            }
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
        // SYNC 输入：【v2 从机】连线即经 SyncChannelRegistry 解析 v2 通道
        //（源侧桥已下沉至 DataTypes SyncSharedState::write 咽喉点自动转写，
        // SyncAutoBridge）；从机按源实例地址（指针键控）resolve。
        // 断线（data == nullptr）detach——跟随中在播先原地定格零 seek（先停
        // 后清源），本地接管态不打断。换源必须重新 resolve+attach（R1 教训：
        // 句柄不换、沿基准残留 → 换线幽灵态）。
        if (portIndex == 4) {
            auto sd = (data != nullptr) ? std::dynamic_pointer_cast<SyncData>(data) : nullptr;
            auto v1Source = sd ? sd->getSharedState() : nullptr;
            if (!v1Source && m_follower && m_follower->isFollowing() && m_playing) {
                syncFreezePause();
            }
            m_syncSource = v1Source;   // 重试基准（拔线清空）
            m_syncRetryTimer->stop();
            if (m_follower) {
                m_follower->detach();
                if (v1Source) {
                    if (auto channel = NodeDataTypes::syncv2::SyncChannelRegistry::instance()
                                           .resolve(v1Source.get())) {
                        m_follower->attach(channel);
                    } else {
                        // 源尚未 write 过（桥未建通道）：不锁死，40ms 重试至
                        // 源首写后 resolve 成功收敛（防连线早于源首写的窗口）
                        m_syncRetryTimer->start();
                    }
                }
            }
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
        // 【v2 桥】write 内部已自动转写 v2（SyncAutoBridge 咽喉点钩子）。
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
     * 【v2 resolve 落空重试拍】源 v1 快照首写前 SyncAutoBridge 未建通道，
     * 连线拍 resolve 落空——40ms 重试直到源首写建通道（成功即停）；拔线
     * （m_syncSource 清空）即停。attach 幂等（内部先 detach），重复进入安全。
     */
    void retrySyncAttach() {
        if (!m_syncSource || !m_follower) {
            m_syncRetryTimer->stop();
            return;
        }
        auto channel = NodeDataTypes::syncv2::SyncChannelRegistry::instance()
                           .resolve(m_syncSource.get());
        if (!channel) {
            return;   // 源尚未 write（通道未建）：下拍重试
        }
        m_follower->attach(channel);   // attach 内部先 detach，重复调用安全
        m_syncRetryTimer->stop();
    }

    /**
     * 【v2 Clocked 从机四命令动作】（经 SyncFollowerAdapter 装配，决策在基类）：
     * - applySyncPlay：EOF 待命守卫（非循环且恢复点超时长拒收，基类重试状态机
     *   等源回拉 Locate）→ committed==恢复点直接起播（零定位零跳变）→ 否则
     *   setCurrentFrame 定位后起播（忠实，非回跳；时间轴定位走帧号，禁解码 seek）。
     * - applySyncStop：syncFreezePause 定格（12-09 X 方案：onPausePlay 推进停、
     *   播放头原地不归零）+ 播放头与命令权威位差 >1 帧才 setCurrentFrame 对齐
     *   （Stop 权威位与本地冻结位本应 ≤1 帧，此为防御）。
     * - applySyncLocate：setCurrentFrame 忠实跳（唯一无 Play 的位置突变来源）。
     * - applySyncCorrection：TimeLineNodeClock 无变速接口，Slew 物理不可实现
     *   降级为 Step 微步（每拍 ≤1 帧丢/补）；Seek 由 setCurrentFrame 实现
     *   （基类已限频 ≥200ms）。
     * 面板读数 = clock 播放头帧（currentFrameChanged → reportEnginePosition
     * 回报基类 committed，三位一体）。
     */
    NodeDataTypes::syncv2::expected<void, NodeDataTypes::syncv2::Refusal>
    applySyncPlay(const NodeDataTypes::syncv2::SyncCommand& cmd) {
        if (!model || !model->getClock()) {
            return NodeDataTypes::syncv2::unexpected(
                NodeDataTypes::syncv2::Refusal::EngineBusy);
        }
        auto* clock = model->getClock();
        const double fps = clock->getFrameRate();
        const qint64 maxFrames = clock->getMaxFrames();
        if (!m_looping && maxFrames > 0 && fps > 0.0
                && cmd.positionSec * fps >= double(maxFrames)) {
            // 源位置已超出时间线时长：拒收待命（基类重试状态机接管，等 Locate）
            return NodeDataTypes::syncv2::unexpected(
                NodeDataTypes::syncv2::Refusal::EofStandby);
        }
        // 命令路径触发本地走带：置守卫抑制接管判定（防 Play 自挂起）
        m_syncCmdGuard = true;
        const bool zeroSeek = m_follower
            && qFuzzyCompare(m_follower->committedSec() + 1.0, cmd.positionSec + 1.0);
        if (!zeroSeek && fps > 0.0) {
            clock->setCurrentFrame(qint64(std::llround(cmd.positionSec * fps)));
        }
        setPlaying(true);   // 定格点续播：零定位零跳变
        m_syncCmdGuard = false;
        return {};
    }

    /** Stop：定格不归零（复用 syncFreezePause 本体）；>1 帧防御性对齐 */
    void applySyncStop(const NodeDataTypes::syncv2::SyncCommand& cmd) {
        syncFreezePause();
        auto* clock = model ? model->getClock() : nullptr;
        if (!clock) {
            return;
        }
        const double fps = clock->getFrameRate();
        if (fps > 0.0) {
            const qint64 cmdFrame = qint64(std::llround(cmd.positionSec * fps));
            // 差 ≤1 帧只对齐光标不动解码（Stop 权威位与本地冻结位本应 ≤1 帧）
            if (std::abs(cmdFrame - clock->getCurrentFrame()) > 1) {
                clock->setCurrentFrame(cmdFrame);
            }
        }
    }

    /** Locate：忠实跳到新位（唯一无 Play 的位置突变来源） */
    void applySyncLocate(const NodeDataTypes::syncv2::SyncCommand& cmd) {
        auto* clock = model ? model->getClock() : nullptr;
        if (!clock) {
            return;
        }
        const double fps = clock->getFrameRate();
        if (fps > 0.0) {
            clock->setCurrentFrame(qint64(std::llround(cmd.positionSec * fps)));
        }
    }

    /**
     * 纠偏动作（决策在基类伺服律）：Slew 需连续微速，TimeLineNodeClock 无变速
     * 接口（无 setRate）物理不可实现——owner 裁决降级为 Step 微步（每拍 ≤1 帧
     * 丢/补）；Seek 硬拉（基类已限频 ≥200ms）。
     */
    void applySyncCorrection(double errSec, NodeDataTypes::syncv2::SyncFollowerBase::Correct how) {
        auto* clock = model ? model->getClock() : nullptr;
        if (!clock || how == NodeDataTypes::syncv2::SyncFollowerBase::Correct::None) {
            return;
        }
        const double fps = clock->getFrameRate();
        if (fps <= 0.0) {
            return;
        }
        if (how == NodeDataTypes::syncv2::SyncFollowerBase::Correct::Seek) {
            clock->setCurrentFrame(qint64(std::llround(
                (m_follower->committedSec() + errSec) * fps)));
            return;
        }
        // Slew/Step 统一微步：每拍 ≤1 帧丢/补（本地 Internal tick 继续推进
        // 填充帧间空隙，外部驱动为主、本地 tick 为辅）
        const qint64 cur = clock->getCurrentFrame();
        clock->setCurrentFrame(errSec > 0.0 ? cur + 1 : cur - 1);
    }

private:
    TimeLineNodeModel* model;
    Nodes::TimelineInterface* widget;
    bool m_playing = false;
    bool m_looping = false;
    qint64 m_currentFrame = 0;

    // ---- 节点间同步（SyncData 体系）----
    std::shared_ptr<SyncSharedState> m_syncPublisher;  ///< 主机：发布时间线播放头
    std::shared_ptr<SyncSharedState> m_syncSource;     ///< 从机：待/已 attach 的源句柄（resolve 落空重试基准）
    QTimer* m_syncRetryTimer = nullptr;                ///< resolve 落空重试拍（源首写建通道后收敛即停）
    std::unique_ptr<NodeDataTypes::syncv2::SyncFollowerAdapter> m_follower;  ///< 【v2 Clocked 伺服从机】决策在基类
    bool m_syncCmdGuard = false;   ///< v2 命令路径触发本地走带时置位（防 Play 自挂起）
    // unordered_map<unsigned int, QVariant> in_dictionary;
    // unordered_map<unsigned int, QVariant> out_dictionary;
    // QString value;

signals:
    void playingChanged(bool playing);
    void loopingChanged(bool looping);
    void currentFrameChanged(qint64 frame);

};
