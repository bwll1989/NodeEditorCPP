//
// Created by WuBin on 2025/8/21.
//
#include "UniversePlaybackDataModel.hpp"
#include "Common/DataTypes/Sync/SyncChannelRegistry.h"
#include <QFile>
#include <QCoreApplication>
using namespace Nodes;

UniversePlaybackDataModel::UniversePlaybackDataModel()
{
    InPortCount = 5;   // 0=PLAY 1=LOOP 2=STOP 3=CLEAR 4=SYNC（从机跟随源）
    OutPortCount = 5;  // 初始 4 个 Universe 输出 + 末端口 SYNC 发布；openVideo 后按视频高度调整
    PortEditable = true;
    CaptionVisible = true;
    Caption = "Universe Playback";
    WidgetEmbeddable = false;
    Resizable = false;
    
    // 初始化FFmpeg
    initializeFFmpeg();
    playbackTimer = new QTimer(this);
    playbackTimer->setInterval(1000 / AppConstants::ARTNET_OUTPUT_FPS); // 50fps
    connect(playbackTimer, &QTimer::timeout, this, &UniversePlaybackDataModel::onPlaybackTimer);

    // ── SYNC 双角色 ──
    // 主机侧：发布本节点回放位置（每帧心跳 + 停止定格），供下游节点跟随
    //（v1 write 链路零改动，SyncAutoBridge 在 write 咽喉点自动转写 v2 通道）
    m_syncPublisher = std::make_shared<SyncSharedState>(QStringLiteral("UniversePlayback"));
    // 从机侧：【v2 Clocked 伺服从机】订阅外部同步源通道，决策（命令去重/
    // 失联守卫/伺服律）全在 SyncFollowerBase，本节点只装配四命令动作；
    // v1 m_syncWatcher 轮询 + 沿事件订阅 + SyncFollowGuard 沿转译全部退役。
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
            // 帧格=媒体帧率（openVideo 后生效；伺服保持带/纠偏档随帧长缩放）
            dm.framesPerSec = (m_fps > 0.0) ? m_fps : 25.0;
            dm.periodSec    = 0.0;
            // 【latencySec 申报】DMX 输出位=引擎写入位：onPlaybackTimer 解码
            // 出帧即按帧 PTS 发布（extractAndUpdateDmxData 同拍发射），无解码
            // 缓冲超前量 → 申报 0（可听/可见位=写入位）
            dm.latencySec   = 0.0;
            return dm;
        });

    // 【v2 resolve 落空重试拍】（同 Audio/Video Decoder 形态）：源 v1 快照
    // 未 write 过时 SyncAutoBridge 尚未建通道（通道只在 write/setActive/
    // 析构咽喉点 ensure）——连线事件拍 resolve 落空不能锁死：本 timer 40ms
    // 重试，源首写后收敛即停。
    m_syncRetryTimer = new QTimer(this);
    m_syncRetryTimer->setInterval(40);
    connect(m_syncRetryTimer, &QTimer::timeout,
            this, &UniversePlaybackDataModel::retrySyncAttach);

    // 连接界面信号
    connect(widget->universeSpinBox, &IntDragValueWidget::valueChanged,
        this, [this](int val) { setUniverse(val); });
    connect(widget->subnetSpinBox, &IntDragValueWidget::valueChanged,
        this, [this](int val) { setSubnet(val); });
    connect(widget->netSpinBox, &IntDragValueWidget::valueChanged,
        this, [this](int val) { setNet(val); });

    // 连接控制按钮信号
    connect(widget, &Nodes::UniversePlaybackInterface::clearDataClicked,
        this, &UniversePlaybackDataModel::onClearDataClicked);
        
    connect(widget, &Nodes::UniversePlaybackInterface::selectFileClicked,
        this, [this](QString fileName) { setFileName(fileName); });
        
    connect(widget->playButton, &QPushButton::clicked,
        this, [this](bool checked) { setIsPlaying(checked); });
    
    // 连接循环播放信号
    connect(widget, &Nodes::UniversePlaybackInterface::loopStateChanged,
        this, [this](bool checked) { setIsLooping(checked); });
    {
        NodeDelegateModel::ExternalBinding b;
        b.member = "universe";
        b.control=widget->universeSpinBox;
        AbstractDelegateModel::registerExternalBinding("/universe", this, b);
    }
    {
        NodeDelegateModel::ExternalBinding b;
        b.member = "subnet";
        b.control=widget->subnetSpinBox;
        AbstractDelegateModel::registerExternalBinding("/subnet",this, b);
    }
    {
        NodeDelegateModel::ExternalBinding b;
        b.member = "net";
        b.control=widget->netSpinBox;
        AbstractDelegateModel::registerExternalBinding("/net", this, b);
    }
    {
        NodeDelegateModel::ExternalBinding b;
        b.member = "clear";
        b.control=widget->clearButton;
        AbstractDelegateModel::registerExternalBinding("/clear", this, b);
    }
    {
        NodeDelegateModel::ExternalBinding b;
        b.member = "isPlaying";
        b.control=widget->playButton;
        AbstractDelegateModel::registerExternalBinding("/play", this, b);
    }
    {
        NodeDelegateModel::ExternalBinding b;
        b.member = "isLooping";
        b.control=widget->loopCheckBox;
        AbstractDelegateModel::registerExternalBinding("/loop", this, b);
    }
    {
        NodeDelegateModel::ExternalBinding b;
        b.member = "fileName";
        b.control=widget->_fileSelectComboBox;
        AbstractDelegateModel::registerExternalBinding("/filename", this, b);
    }

    // NodeDelegateModel::registerExternalControl("/universe", widget->universeSpinBox);
    // NodeDelegateModel::registerExternalControl("/subnet", widget->subnetSpinBox);
    // NodeDelegateModel::registerExternalControl("/net", widget->netSpinBox);
    // NodeDelegateModel::registerExternalControl("/clear", widget->clearButton);
    // NodeDelegateModel::registerExternalControl("/play", widget->playButton);
    // NodeDelegateModel::registerExternalControl("/stop", widget->stopButton);
    // NodeDelegateModel::registerExternalControl("/loop", widget->loopCheckBox);
    // NodeDelegateModel::registerExternalControl("/filename", widget->_fileSelectComboBox);
}

    
void UniversePlaybackDataModel::afterModelReady() {
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/universe"), this, SLOT(onGlobalEvent(GlobalEvent)));
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/subnet"), this, SLOT(onGlobalEvent(GlobalEvent)));
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/net"), this, SLOT(onGlobalEvent(GlobalEvent)));
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/clear"), this, SLOT(onGlobalEvent(GlobalEvent)));
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/play"), this, SLOT(onGlobalEvent(GlobalEvent)));
    // GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/stop"), this, SLOT(onGlobalEvent(GlobalEvent)));
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/loop"), this, SLOT(onGlobalEvent(GlobalEvent)));
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/filename"), this, SLOT(onGlobalEvent(GlobalEvent)));
    GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/position"), this, SLOT(onGlobalEvent(GlobalEvent)));
}

void UniversePlaybackDataModel::setUniverse(int universe) {
    QMutexLocker locker(&m_mutex);
    if (m_universe == universe) return;
    m_universe = universe;
    {
        QSignalBlocker blocker(widget->universeSpinBox);
        widget->universeSpinBox->setValue(m_universe);
    }
    updateAllUniverseDataInternal();
    emit universeChanged(m_universe);

}

void UniversePlaybackDataModel::setSubnet(int subnet) {
    QMutexLocker locker(&m_mutex);
    if (m_subnet == subnet) return;
    m_subnet = subnet;
    {
        QSignalBlocker blocker(widget->subnetSpinBox);
        widget->subnetSpinBox->setValue(m_subnet);
    }
    updateAllUniverseDataInternal();
    emit subnetChanged(m_subnet);

}

void UniversePlaybackDataModel::setNet(int net) {
    QMutexLocker locker(&m_mutex);
    if (m_net == net) return;
    m_net = net;
    {
        QSignalBlocker blocker(widget->netSpinBox);
        widget->netSpinBox->setValue(m_net);
    }
    updateAllUniverseDataInternal();
    emit netChanged(m_net);

}

void UniversePlaybackDataModel::setIsLooping(bool looping) {
    QMutexLocker locker(&m_mutex);
    if (m_isLooping == looping) return;
    m_isLooping = looping;
    {
        QSignalBlocker blocker(widget->loopCheckBox);
        widget->loopCheckBox->setChecked(m_isLooping);
    }
    emit isLoopingChanged(m_isLooping);

}

void UniversePlaybackDataModel::setIsPlaying(bool playing) {
    QMutexLocker locker(&m_mutex);
    if (m_isPlaying == playing) return;
    
    if (playing) {
        if (m_formatContext) {
            startPlayback();
        } else {
            // Can't play if no file loaded
             // Maybe try to reload if filename exists?
             if (!m_fileName.isEmpty()) {
                 if(openVideo(AppConstants::MEDIA_LIBRARY_STORAGE_DIR + "/" + m_fileName)) {
                     startPlayback();
                 }
             }
        }
    } else {
        stopPlayback();
    }
    if (widget->playButton->isChecked()!=m_isPlaying) {
        widget->playButton->blockSignals(true);
        widget->playButton->setChecked(m_isPlaying);
        widget->playButton->blockSignals(false);
    }
    // 【v2 本地接管语义】（12-08 象限，对齐 Audio/Video Decoder）：用户意志
    // 路径分派接管；命令路径经 m_syncCmdGuard 抑制（防 Play 命令自挂起）
    if (!m_syncCmdGuard) {
        syncTakeoverOnLocalTransport(playing);
    }
    emit isPlayingChanged(m_isPlaying);
}

void UniversePlaybackDataModel::setFileName(const QString& fileName) {
    QMutexLocker locker(&m_mutex);
    if (m_fileName == fileName) return;
    m_fileName = fileName;
    {
        QSignalBlocker blocker(widget->_fileSelectComboBox);
        widget->_fileSelectComboBox->setText(m_fileName);
    }
    
    if (!m_fileName.isEmpty()) {
        auto filePath = AppConstants::MEDIA_LIBRARY_STORAGE_DIR + "/" + m_fileName;
        if (openVideo(filePath)) {
            widget->updateFileInfo(filePath, m_duration, m_fps, m_videoHeight);
            updateNodeState(QtNodes::NodeValidationState::State::Valid);
        } else {
             updateNodeState(QtNodes::NodeValidationState::State::Error, "cannot open file");
             widget->showError(QStringLiteral("Cannot open video file"));
        }
    }
    
    emit fileNameChanged(m_fileName);
}

void UniversePlaybackDataModel::onGlobalEvent(const GlobalEvent& ev) {
    if (ev.kind == GlobalEventKind::Command) {
        QString localPath = ev.address.mid(ev.address.lastIndexOf("/") + 1);
        if (localPath == "universe") setUniverse(ev.payload.toInt());
        else if (localPath == "subnet") setSubnet(ev.payload.toInt());
        else if (localPath == "net") setNet(ev.payload.toInt());
        else if (localPath == "loop") setIsLooping(ev.payload.toBool());
        else if (localPath == "play") setIsPlaying(ev.payload.toBool());
        // else if (localPath == "stop") setIsPlaying(false);
        else if (localPath == "clear") onClearDataClicked();
        else if (localPath == "filename") setFileName(ev.payload.toString());
        else if (localPath == "position") setPosition(ev.payload.toDouble());
    }
}

QString UniversePlaybackDataModel::portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const
{
    if (portType == PortType::Out) {
        if (portIndex + 1 >= OutPortCount) return "SYNC";  // 末端口 = 同步发布
        return QString("UNIVERSE%1").arg(portIndex + 1);  // UNIVERSE1, UNIVERSE2, ...
    }
    else if (portType == PortType::In) {
        switch (portIndex) {
            case 0: return "PLAY";
            case 1: return "LOOP";
            case 2: return "STOP";
            case 3: return "CLEAR";
            case 4: return "SYNC";
            default: return "";
        }
    }
    return "";
}

NodeDataType UniversePlaybackDataModel::dataType(PortType portType, PortIndex portIndex) const
{
    if (portType == PortType::In) {
        return (portIndex == 4) ? SyncData().type() : VariableData().type();
    }
    if (portType == PortType::Out) {
        return (portIndex + 1 >= OutPortCount) ? SyncData().type() : VariableData().type();
    }
    return VariableData().type();
}

std::shared_ptr<NodeData> UniversePlaybackDataModel::outData(PortIndex const port)
{
    QMutexLocker locker(&m_mutex);
    // SYNC 发布端口（末端口）：输出共享同步状态句柄（主机角色）
    if (port + 1 >= OutPortCount) {
        return std::make_shared<SyncData>(m_syncPublisher);
    }
    if (port >= 0 && port < universeOutputs.size()) {
        return universeOutputs[port];
    }
    return nullptr;
}

void UniversePlaybackDataModel::setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex)
{
    // SYNC 输入：【v2 从机】连线即经 SyncChannelRegistry 解析 v2 通道（源侧
    // 桥下沉至 SyncSharedState::write 咽喉点自动转写）；从机按源实例地址
    //（指针键控）resolve。断线（data == nullptr）detach——跟随中在播先原地
    // 定格零 seek（先停后清源）；本地接管态（!following，源停后用户手动
    // 走带中）拔线不打断。
    if (portIndex == 4) {
        auto sd = std::dynamic_pointer_cast<SyncData>(data);
        auto v1Source = sd ? sd->getSharedState() : nullptr;
        if (!v1Source && m_follower && m_follower->isFollowing() && m_isPlaying) {
            setIsPlaying(false);
        }
        m_syncSource = v1Source;   // 重试基准（拔线清空）
        m_syncRetryTimer->stop();
        if (m_follower) {
            m_follower->detach();
            if (m_syncSource) {
                if (auto channel = NodeDataTypes::syncv2::SyncChannelRegistry::instance()
                                       .resolve(m_syncSource.get())) {
                    m_follower->attach(channel);
                } else {
                    // 源尚未 write 过（桥未建通道）：不锁死，40ms 重试至源首写
                    // 后 resolve 成功收敛（防连线早于源首写的窗口）
                    m_syncRetryTimer->start();
                }
            }
        }
        return;
    }

    if (!data) return;

    auto variableData = std::dynamic_pointer_cast<VariableData>(data);
    if (!variableData) return;

    bool trigger = variableData->asBool();

    switch (portIndex) {
    case 0: // 播放
        if (trigger) setIsPlaying(true);
        else setIsPlaying(false);
        break;
    case 1: // 循环播放
        setIsLooping(trigger);
        break;
    case 2: // 停止
        if (trigger) setIsPlaying(false);
        break;
    case 3: // 清除数据
        if (trigger) onClearDataClicked();
        break;
    default:
        break;
    }
}

QJsonObject UniversePlaybackDataModel::save() const
{
    // Save uses internal variables, safe to call (mutex usually not needed if GUI thread only, 
    // but if autosave runs in thread, might need lock. Q_PROPERTY usually implies main thread).
    QMutexLocker locker(&m_mutex); 
    QJsonObject modelJson1;
    modelJson1["universe"] = m_universe;
    modelJson1["subnet"] = m_subnet;
    modelJson1["net"] = m_net;
    modelJson1["isLooping"] = m_isLooping;
    modelJson1["videoFilePath"] = m_fileName;
    modelJson1["isPlaying"] = m_isPlaying;
    modelJson1["play"] = m_isPlaying;
    modelJson1["autoPlay"] = m_isPlaying;

    QJsonObject modelJson = NodeDelegateModel::save();
    modelJson["UniverseSettings"] = modelJson1;
    return modelJson;
}

void UniversePlaybackDataModel::load(const QJsonObject &p)
{
    NodeDelegateModel::load(p);

    QJsonObject settings;
    const QJsonValue v = p.value(QStringLiteral("UniverseSettings"));
    if (v.isObject()) {
        settings = v.toObject();
    } else {
        settings = p;
    }

    bool shouldPlay = false;
    if (settings.contains(QStringLiteral("play"))) {
        shouldPlay = settings[QStringLiteral("play")].toBool();
    } else if (settings.contains(QStringLiteral("isPlaying"))) {
        shouldPlay = settings[QStringLiteral("isPlaying")].toBool();
    } else if (settings.contains(QStringLiteral("autoPlay"))) {
        shouldPlay = settings[QStringLiteral("autoPlay")].toBool();
    }

    setUniverse(settings.value(QStringLiteral("universe")).toInt(0));
    setSubnet(settings.value(QStringLiteral("subnet")).toInt(0));
    setNet(settings.value(QStringLiteral("net")).toInt(0));
    setIsLooping(settings.value(QStringLiteral("isLooping")).toBool(false));

    const QString savedFile = settings.value(QStringLiteral("videoFilePath")).toString();
    if (!savedFile.isEmpty() && savedFile != m_fileName) {
        {
            QMutexLocker locker(&m_mutex);
            m_isPlaying = false;
        }
        setFileName(savedFile);
    } else if (!savedFile.isEmpty() && !m_formatContext) {
        {
            QMutexLocker locker(&m_mutex);
            m_isPlaying = false;
            m_fileName = savedFile;
            {
                QSignalBlocker blocker(widget->_fileSelectComboBox);
                widget->_fileSelectComboBox->setText(m_fileName);
            }
            const QString filePath = AppConstants::MEDIA_LIBRARY_STORAGE_DIR + QStringLiteral("/") + m_fileName;
            if (openVideo(filePath)) {
                widget->updateFileInfo(filePath, m_duration, m_fps, m_videoHeight);
                updateNodeState(QtNodes::NodeValidationState::State::Valid);
            } else {
                updateNodeState(QtNodes::NodeValidationState::State::Error, QStringLiteral("cannot open file"));
                widget->showError(QStringLiteral("Cannot open video file"));
            }
        }
        emit fileNameChanged(m_fileName);
    }

    const auto applyPlayState = [this, shouldPlay]() {
        if (shouldPlay) {
            {
                QMutexLocker locker(&m_mutex);
                if (m_isPlaying) {
                    m_isPlaying = false;
                }
            }
            setIsPlaying(true);
        } else {
            setIsPlaying(false);
        }
    };

    if (!savedFile.isEmpty()) {
        const QString absPath = AppConstants::MEDIA_LIBRARY_STORAGE_DIR + QStringLiteral("/") + savedFile;
        if (QFile::exists(absPath)) {
            QTimer::singleShot(100, this, applyPlayState);
            return;
        }
    }

    applyPlayState();
}

void UniversePlaybackDataModel::onClearDataClicked() {
    QMutexLocker locker(&m_mutex);
    // 清空所有DMX数据
    for (int i = 0; i < dmxDataList.size(); i++) {
        dmxDataList[i].fill(0);
    }
    AbstractDelegateModel::stateFeedBack("/clear", true);
    // 更新输出数据
    updateAllUniverseDataInternal();
    AbstractDelegateModel::stateFeedBack("/clear", false);

}

void UniversePlaybackDataModel::onPlaybackTimer() {
    QMutexLocker locker(&m_mutex);

    if (!m_isPlaying || !m_formatContext) {
        return;
    }

    // ── 【v2】从机内联纠偏退役：伺服决策上收 SyncFollowerBase（40ms 网格拍
    // 伺服律 → applySyncCorrection 下发 Step/Seek 动作，落后/超前均纠）；
    // 本拍只负责读帧推进 + 引擎位上报。源位达媒体尾的 EOF 待命由
    // applySyncPlay 拒收（EofStandby）+ 自然 EOF 定格路径共同承担。──

    if (readNextFrame()) {
        extractAndUpdateDmxData();
        if (m_frame) {
            int64_t ts = (m_frame->best_effort_timestamp != AV_NOPTS_VALUE)
                           ? m_frame->best_effort_timestamp
                           : m_frame->pts;
            if (ts != AV_NOPTS_VALUE) {
                m_currentTimestampMs = static_cast<qint64>(ts * m_timeBase * 1000.0);
                widget->currentTimeEdit->setTime(QTime(0,0,0,0).addMSecs(static_cast<int>(m_currentTimestampMs)));
            }
        }
        publishSyncState();   // 主机发布：每帧心跳（位置 + 全局帧锚点）
        // 【v2 Clocked 挂点】引擎积分位上报：committed 三位一体推进（面板
        // 读数=恢复起播点=伺服基准）。跟随中倒退拒报（防回跳守卫，伺服期
        // 收敛靠源位逼近不回拉）；接管态（!following）任意方向合法。
        if (m_follower) {
            const double curSec = m_currentTimestampMs / 1000.0;
            if (!m_follower->isFollowing() || curSec >= m_follower->committedSec()) {
                m_follower->reportEnginePosition(curSec);
            }
        }
    } else {
        if (m_isLooping && !m_syncSource) {
            if (av_seek_frame(m_formatContext, m_videoStreamIndex, 0, AVSEEK_FLAG_BACKWARD) >= 0) {
                avcodec_flush_buffers(m_codecContext);
                m_currentTimestampMs = 0;
                widget->currentTimeEdit->setTime(QTime(0,0,0,0));
            } else {
                setIsPlaying(false);
            }
        } else {
            // EOF：自然结束（从机模式下不本地回绕，等源回拉后由基类
            // Play/Locate 命令自动恢复跟随）
            setIsPlaying(false);
        }
    }
}

void UniversePlaybackDataModel::initializeFFmpeg() {
    static bool initialized = false;
    if (!initialized) {
        avformat_network_init();
        initialized = true;
    }

    m_formatContext = nullptr;
    m_codecContext = nullptr;
    m_codec = nullptr;
    m_frame = nullptr;
    m_packet = nullptr;
    m_videoStreamIndex = -1;
    m_videoWidth = 0;
    m_videoHeight = 0;
    m_timeBase = 0.0;
    m_fps = 25.0;
    m_duration = 0.0;
    m_isPlaying = false;
    currentUniverseCount = 0;
}

void UniversePlaybackDataModel::cleanupFFmpegInternal() {
    // Expects mutex to be locked by caller
    if (m_frame) av_frame_free(&m_frame);
    if (m_packet) av_packet_free(&m_packet);
    if (m_codecContext) avcodec_free_context(&m_codecContext);
    if (m_formatContext) avformat_close_input(&m_formatContext);
    
    m_frame = nullptr;
    m_packet = nullptr;
    m_codecContext = nullptr;
    m_formatContext = nullptr;
}

void UniversePlaybackDataModel::cleanupFFmpeg() {
    QMutexLocker locker(&m_mutex);
    cleanupFFmpegInternal();
}

void UniversePlaybackDataModel::adjustUniverseCount(int videoHeight)
{
    // Expects mutex to be locked by caller (openVideo)
    int newUniverseCount = videoHeight ;

    if (newUniverseCount != currentUniverseCount) {
        dmxDataList.clear();
        universeOutputs.clear();

        for (int i = 0; i < newUniverseCount; ++i) {
            QByteArray universeData;
            universeData.resize(512);
            universeData.fill(char(0x00));
            dmxDataList.append(universeData);

            auto outputData = std::make_shared<VariableData>();
            universeOutputs.append(outputData);
        }

        currentUniverseCount = newUniverseCount;
        // 输出端口数 = Universe 数 + 1（末端口固定为 SYNC 发布端口）
        OutPortCount = newUniverseCount + 1;
    }
}

bool UniversePlaybackDataModel::openVideo(const QString& filename)
{
    // Called by setFileName, which locks mutex.
    // Recursive mutex allows re-locking if needed, but here caller holds it.
    // But since this function is private and called by setFileName which locks, 
    // we don't need another locker if we trust callers. 
    // However, for safety if called from elsewhere:
    // QMutexLocker locker(&m_mutex); 
    // Since setFileName holds lock, and we use Recursive Mutex, this is fine.
    // But let's assume openVideo is internal helper.
    // Wait, it is private.
    // Let's assume caller holds lock.
    
    // cleanupFFmpegInternal expects lock.
    cleanupFFmpegInternal();
    initializeFFmpeg();

    if (avformat_open_input(&m_formatContext, filename.toUtf8().constData(), nullptr, nullptr) < 0) {
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "无法打开视频文件: %1").arg(filename));
        return false;
    }

    if (avformat_find_stream_info(m_formatContext, nullptr) < 0) {
        emit errorOccurred(QStringLiteral("Cannot get stream info"));
        return false;
    }

    m_videoStreamIndex = -1;
    for (unsigned int i = 0; i < m_formatContext->nb_streams; i++) {
        if (m_formatContext->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            m_videoStreamIndex = i;
            break;
        }
    }

    if (m_videoStreamIndex == -1) {
        emit errorOccurred(QStringLiteral("No video stream found"));
        return false;
    }

    AVCodecParameters* codecpar = m_formatContext->streams[m_videoStreamIndex]->codecpar;

    m_videoWidth = codecpar->width;
    m_videoHeight = codecpar->height;

    if (m_videoWidth != 512 || m_videoHeight < 1) {
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "尺寸必须为512x1，当前尺寸: %1x%2").arg(m_videoWidth).arg(m_videoHeight));
        return false;
    }

    adjustUniverseCount(m_videoHeight);

    m_codec = avcodec_find_decoder(codecpar->codec_id);
    if (!m_codec) {
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "未找到合适的解码器"));
        return false;
    }

    if (m_codec->id != AV_CODEC_ID_FFV1) {
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "视频必须使用FFV1编码"));
        return false;
    }

    m_codecContext = avcodec_alloc_context3(m_codec);
    if (!m_codecContext) {
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "无法分配编解码器上下文"));
        return false;
    }

    if (avcodec_parameters_to_context(m_codecContext, codecpar) < 0) {
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "无法复制编解码器参数"));
        return false;
    }

    if (avcodec_open2(m_codecContext, m_codec, nullptr) < 0) {
        emit errorOccurred(QStringLiteral("Cannot open codec"));
        return false;
    }

    m_frame = av_frame_alloc();
    m_packet = av_packet_alloc();

    if (!m_frame || !m_packet) {
        emit errorOccurred(QStringLiteral("Allocation failed"));
        return false;
    }

    AVStream* videoStream = m_formatContext->streams[m_videoStreamIndex];
    m_timeBase = av_q2d(videoStream->time_base);
    m_fps = av_q2d(videoStream->r_frame_rate);
    m_duration = m_formatContext->duration / (double)AV_TIME_BASE;

    m_currentTimestampMs = 0;
    widget->currentTimeEdit->setTime(QTime(0,0,0,0));
    // m_fileName is set by caller
    return true;
}

void UniversePlaybackDataModel::startPlayback() {
    // Expects mutex to be locked
    if (!m_formatContext) {
        return;
    }

    m_isPlaying = true;
    widget->updatePlaybackState(true);
    // 位置显示保留当前值：从机起播由 Play 命令权威位定位（committed==恢复点
    // 零定位续播），避免显示跳 0
    publishSyncState();   // 主机发布：起播即发一次快照
    playbackTimer->start();
}

void UniversePlaybackDataModel::stopPlayback() {
    // Expects mutex to be locked
    m_isPlaying = false;
    playbackTimer->stop();
    publishSyncState();   // 定格快照：位置=当前值、playing=false，跟随端联动停止
    widget->updatePlaybackState(false);

    if (m_formatContext && !m_syncSource) {
        // 非从机：回卷到起点（从机以源为准，保持当前定格位置待命）
        av_seek_frame(m_formatContext, m_videoStreamIndex, 0, AVSEEK_FLAG_BACKWARD);
        m_currentTimestampMs = 0;
        widget->currentTimeEdit->setTime(QTime(0,0,0,0));
    }
}

NodeDataTypes::syncv2::expected<void, NodeDataTypes::syncv2::Refusal>
UniversePlaybackDataModel::applySyncPlay(const NodeDataTypes::syncv2::SyncCommand& cmd)
{
    if (!m_formatContext) {
        // 媒体未加载：引擎忙拒收（基类按同 seq 语义重试；用户装载文件后收敛）
        return NodeDataTypes::syncv2::unexpected(
            NodeDataTypes::syncv2::Refusal::EngineBusy);
    }
    if (m_duration > 0.0 && cmd.positionSec >= m_duration - 0.05) {
        // 源位置已超出本媒体时长：拒收待命（基类重试状态机接管，等源回拉
        // Locate）——防「起播→EOF 停止→又起播」闪烁循环（v1 同款守卫语义）
        return NodeDataTypes::syncv2::unexpected(
            NodeDataTypes::syncv2::Refusal::EofStandby);
    }
    // 命令路径触发本地走带：置守卫抑制接管判定（防 Play 命令自挂起）
    m_syncCmdGuard = true;
    const bool zeroSeek = m_follower
        && qFuzzyCompare(m_follower->committedSec() + 1.0, cmd.positionSec + 1.0);
    if (!zeroSeek) {
        seekToSec(cmd.positionSec);   // 首挂/源跳位超带：显式定位（seekToSec 自带时长钳界）
    }
    setIsPlaying(true);   // 定格点续播：零定位零跳变
    m_syncCmdGuard = false;
    return {};
}

void UniversePlaybackDataModel::applySyncStop(const NodeDataTypes::syncv2::SyncCommand& cmd)
{
    // 原地定格零 seek：setIsPlaying(false) 的非从机回卷判断（!m_syncSource）
    // 因源句柄尚在不触发，播放头不动=构造性零跳变（v1 syncApplyStopEdge 语义）
    m_syncCmdGuard = true;
    setIsPlaying(false);
    m_syncCmdGuard = false;
    // 防御对齐：定格位与命令权威位差 >1 帧才显式对齐（正常 ≤沿发现延迟）
    const double frozenSec = m_currentTimestampMs / 1000.0;
    if (std::fabs(cmd.positionSec - frozenSec) > 0.04) {
        seekToSec(cmd.positionSec);
    }
}

void UniversePlaybackDataModel::applySyncLocate(const NodeDataTypes::syncv2::SyncCommand& cmd)
{
    seekToSec(cmd.positionSec);   // 忠实跳到新位（唯一无 Play 的位置突变来源）
}

void UniversePlaybackDataModel::applySyncCorrection(
    double errSec, NodeDataTypes::syncv2::SyncFollowerBase::Correct how)
{
    if (!m_follower || how == NodeDataTypes::syncv2::SyncFollowerBase::Correct::None) {
        return;
    }
    if (how == NodeDataTypes::syncv2::SyncFollowerBase::Correct::Slew) {
        return;   // 引擎无变速原语：Slew 降级「等下拍」（漂移自然进 Step/Seek 档）
    }
    if (!m_isPlaying) {
        return;   // 定格/待命态不纠偏（与 v1「仅源跟随态在播纠偏」一致）
    }
    // Step（err ≤2 帧小跳；FFV1 全 intra，seek 廉价帧精确）与 Seek（>2 帧，
    // 基类限频 ≥200ms）均走 seekToSec——目标=伺服基准+误差=源权威外推位
    //（已补偿源申报 latencySec），落后/超前均纠（v1 双向纠偏语义保留）
    seekToSec(m_follower->committedSec() + errSec);
}

void UniversePlaybackDataModel::syncTakeoverOnLocalTransport(bool playing)
{
    if (!m_follower) {
        return;
    }
    if (playing) {
        // 本地起播：脱离跟随（committed 属主权转本地；命令消费暂停但水位
        // 照常推进，源 Play 沿经白名单自动重新跟随=重新跟随）
        m_follower->suspendFollowing();
        return;
    }
    bool srcPlaying = false;
    if (m_syncSource) {
        const auto st = m_syncSource->read();
        srcPlaying = st.active && st.playing;
    }
    if (m_follower->isFollowing() && srcPlaying) {
        m_follower->suspendFollowing();   // 源播放中=脱离（防伺服把用户拽回源位）
    } else {
        m_follower->resumeFollowing();    // 源暂停中=回归对齐（下拍首见活跃源再同步）
    }
}

void UniversePlaybackDataModel::seekToSec(double sec) {
    QMutexLocker locker(&m_mutex);
    if (!m_formatContext || m_videoStreamIndex < 0 || m_timeBase <= 0.0) {
        return;
    }
    if (m_duration > 0.0) {
        sec = qBound(0.0, sec, m_duration);
    }
    if (sec < 0.0) sec = 0.0;

    if (av_seek_frame(m_formatContext, m_videoStreamIndex,
                      static_cast<int64_t>(sec / m_timeBase), AVSEEK_FLAG_BACKWARD) >= 0) {
        if (m_codecContext) {
            avcodec_flush_buffers(m_codecContext);
        }
    }
    m_currentTimestampMs = static_cast<qint64>(sec * 1000.0);
    widget->currentTimeEdit->setTime(QTime(0,0,0,0).addMSecs(static_cast<int>(m_currentTimestampMs)));
    emit positionChanged(sec);
}

void UniversePlaybackDataModel::setPosition(double sec)
{
    seekToSec(sec);
}

void UniversePlaybackDataModel::publishSyncState()
{
    // Expects mutex to be locked (timer / start / stop paths)
    if (!m_syncPublisher) {
        return;
    }
    m_syncPublisher->write(m_currentTimestampMs / 1000.0,
                           TimestampGenerator::getInstance()->getCurrentFrameCount(),
                           m_isPlaying);
}

void UniversePlaybackDataModel::retrySyncAttach()
{
    // 【v2 resolve 落空重试拍】源 v1 快照首写前 SyncAutoBridge 未建通道，
    // 连线拍 resolve 落空——40ms 重试直到源首写建通道（成功即停）；拔线
    // （m_syncSource 清空）即停。attach 幂等（内部先 detach），重复进入安全。
    if (!m_syncSource || !m_follower) {
        m_syncRetryTimer->stop();
        return;
    }
    auto channel = NodeDataTypes::syncv2::SyncChannelRegistry::instance()
                       .resolve(m_syncSource.get());
    if (!channel) {
        return;   // 源尚未 write（通道未建）：下拍重试
    }
    m_follower->attach(channel);
    m_syncRetryTimer->stop();
}

bool UniversePlaybackDataModel::readNextFrame() {
    // Expects mutex to be locked
    if (!m_formatContext || !m_codecContext) {
        return false;
    }

    while (av_read_frame(m_formatContext, m_packet) >= 0) {
        if (m_packet->stream_index == m_videoStreamIndex) {
            if (avcodec_send_packet(m_codecContext, m_packet) < 0) {
                av_packet_unref(m_packet);
                continue;
            }

            int ret = avcodec_receive_frame(m_codecContext, m_frame);
            av_packet_unref(m_packet);

            if (ret == 0) {
                return true;
            } else if (ret == AVERROR(EAGAIN)) {
                continue;
            } else {
                return false;
            }
        }
        av_packet_unref(m_packet);
    }

    return false;
}

void UniversePlaybackDataModel::extractAndUpdateDmxData() {
    // Expects mutex to be locked
    if (!m_frame || !m_frame->data[0]) {
        return;
    }

    int universeCount = m_videoHeight;
    int channelsPerUniverse = 512;
    int usableWidth = qMin(m_videoWidth, channelsPerUniverse);

    for (int universe = 0; universe < universeCount; ++universe) {
        // dmxDataList accessed here
        QByteArray& dmxData = dmxDataList[universe];
        
        // Ensure size is correct (should be from adjustUniverseCount)
        if (dmxData.size() != channelsPerUniverse) {
             dmxData.resize(channelsPerUniverse);
             dmxData.fill(char(0x00));
        }

        const uint8_t* rowData = m_frame->data[0] + universe * m_frame->linesize[0];

        if (m_frame->format == AV_PIX_FMT_GRAY8) {
            for (int col = 0; col < usableWidth; ++col) {
                dmxData[col] = char(rowData[col]);
            }
        } else {
            // Assume RGBA/RGB, but check logic. 
            // Original code: const uint8_t* pixelData = rowData + col * 4; dmxData[col] = char(pixelData[0]);
            // This takes R channel of each pixel.
            for (int col = 0; col < usableWidth; ++col) {
                const uint8_t* pixelData = rowData + col * 4; 
                dmxData[col] = char(pixelData[0]);            
            }
        }
    }

    updateAllUniverseDataInternal();
}

void UniversePlaybackDataModel::updateAllUniverseDataInternal() {
    // Expects mutex to be locked
    for (int i = 0; i < currentUniverseCount; i++) {
        updateUniverseData(i);
    }
}

void UniversePlaybackDataModel::updateUniverseData(int universeIndex) {
    // Expects mutex to be locked
    if (universeIndex < 0 || universeIndex >= universeOutputs.size()) {
        return;
    }

    universeOutputs[universeIndex] = std::make_shared<VariableData>();

    QVariantMap artnetPacket;

    artnetPacket["protocol"] = "Art-Net";
    artnetPacket["version"] = 14;
    artnetPacket["opcode"] = 0x5000;

    int baseUniverse = m_universe;
    int subnet = m_subnet;
    int net = m_net;
    int currentUniverse = (baseUniverse + universeIndex) % 16;

    artnetPacket["universe"] = currentUniverse;
    artnetPacket["subnet"] = subnet;
    artnetPacket["net"] = net;

    int fullUniverse = (net << 8) | (subnet << 4) | currentUniverse;
    artnetPacket["fullUniverse"] = fullUniverse;

    QVariantList dmxList;
    const QByteArray& dmx = dmxDataList[universeIndex];
    dmxList.reserve(512);
    for (int i = 0; i < 512; ++i) {
        dmxList.append(int(static_cast<unsigned char>(dmx[i])));
    }
    artnetPacket["dmxData"] = dmxList;
    artnetPacket["dataLength"] = 512;

    int activeChannels = 0;
    artnetPacket["activeChannels"] = activeChannels;
    artnetPacket["timestamp"] = QDateTime::currentMSecsSinceEpoch();
    
    universeOutputs[universeIndex]->insert("default", artnetPacket);
    Q_EMIT dataUpdated(universeIndex);
}
