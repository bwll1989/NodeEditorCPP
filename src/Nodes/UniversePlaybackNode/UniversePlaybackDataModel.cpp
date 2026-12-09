//
// Created by WuBin on 2025/8/21.
//
#include "UniversePlaybackDataModel.hpp"
#include <QFile>
#include <QPointer>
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
    m_syncPublisher = std::make_shared<SyncSharedState>(QStringLiteral("UniversePlayback"));
    // 从机侧：轮询同步源播放态，联动启停（位置纠偏在播放定时器内完成）
    m_syncWatcher = new QTimer(this);
    m_syncWatcher->setInterval(NodeDataTypes::kSyncSampleBudgetMs); // 25Hz：采样窗义务统一（协议头误差预算）
    connect(m_syncWatcher, &QTimer::timeout, this, &UniversePlaybackDataModel::onSyncWatchTick);
    m_syncWatcher->start();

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
             widget->showError(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "无法打开视频文件"));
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
    // SYNC 输入：绑定从机跟随源（断开时 data 为空 → 清源，停止跟随）
    if (portIndex == 4) {
        auto sd = std::dynamic_pointer_cast<SyncData>(data);
        auto* newSource = sd ? sd->getSharedState().get() : nullptr;
        // 拔线（协议 v3）：原地定格零 seek——跟随态在播先停机（拔线拍旧
        // 句柄尚在 → stopPlayback 非从机回卷判断不触发，定格当前位，播放头
        // 不动=构造性零跳变；v3：A' 拉齐 seek 退役）；本地接管态
        // （m_syncFollowing=false，源停后用户手动走带中）拔线不打断。
        if (!newSource && m_syncSource && m_isPlaying && m_syncFollowing) {
            setIsPlaying(false);
        }
        // 沿事件订阅随源句柄切换：退订旧源→订阅新源（write 线程回调只排队，
        // QPointer 守卫接收者，GUI 线程落地 onSyncEdgeEvent）
        if (m_syncSource && m_syncEdgeListenerId) {
            m_syncSource->removeEdgeListener(m_syncEdgeListenerId);
        }
        m_syncEdgeListenerId = 0;
        m_syncSource = sd ? sd->getSharedState() : nullptr;
        if (m_syncSource) {
            QPointer<UniversePlaybackDataModel> guard(this);
            m_syncEdgeListenerId = m_syncSource->addEdgeListener(
                [guard](const NodeDataTypes::SyncEdgeEvent& ev) {
                    if (!guard) return;   // 节点已亡（write 锁外分发悬垂兜底）
                    QMetaObject::invokeMethod(guard, [guard, ev]() {
                        guard->onSyncEdgeEvent(ev);
                    }, Qt::QueuedConnection);
                });
        }
        m_syncFollowing = false;
        m_syncGuard.reset();  // 重置跟随守卫，防旧源心跳基线把新源首拍误判为失联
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
                widget->showError(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "无法打开视频文件"));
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

    // ── 从机纠偏（仅源跟随态：源播放中才纠偏对齐；本地接管态（源暂停时
    // 手动走带）不被定格快照拖回，源播放沿由 watcher 重新接管）──
    // 源位置已达/超出媒体末尾 → 停止定格（不本地回绕，等源回拉后由 watcher 恢复）；
    // 偏差超过 1.5 帧时长 → 直接 seek 对齐（落后或超前均纠）。
    if (m_syncSource && m_syncFollowing) {
        const double expected = m_syncSource->expectedNowSec();
        const double current = m_currentTimestampMs / 1000.0;
        const double frameDur = (m_fps > 0.0) ? 1.0 / m_fps : m_syncDeadZoneSec;
        if (m_duration > 0.0 && expected >= m_duration - frameDur) {
            setIsPlaying(false);   // 递归锁：本函数已持锁
            return;
        }
        // 纠偏目标=源外推+1采样窗（2026-12-09 方案3：与停机拉齐锚/恢复沿
        // 定格点续播同相位——本地驻留恒=源+1采样窗固定相位，裸 expected
        // 目标会把该相位当偏差往回拽（60fps 死区 1.5帧≈25ms<40ms 必触发
        // =恢复后一拍回跳），25/30fps 死区 ≥50ms 带内不纠偏）
        const double target = expected
            + double(NodeDataTypes::kSyncSampleBudgetMs) / 1000.0;
        if (std::abs(target - current) > frameDur * 1.5) {
            seekToSec(target);
        }
    }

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
            // EOF：自然结束（从机模式下不本地回绕，等源回拉后由 watcher 自动恢复）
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
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "无法获取流信息"));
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
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "未找到视频流"));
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
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "无法打开编解码器"));
        return false;
    }

    m_frame = av_frame_alloc();
    m_packet = av_packet_alloc();

    if (!m_frame || !m_packet) {
        emit errorOccurred(QCoreApplication::translate("Nodes::UniversePlaybackDataModel", "内存分配失败"));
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
    // 位置显示保留当前值：从机由 watcher 先定位到源位置再起播，避免显示跳 0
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

void UniversePlaybackDataModel::syncApplyStopEdge() {
    // 【v3】停止沿统一动作：原地定格零 seek——setIsPlaying(false) 的
    // 非从机回卷判断（!m_syncSource）因源句柄尚在不触发，定格在当前位
    // （播放头不动=构造性零跳变；A' 拉齐 seek 退役，跨端定格互差=各端
    // 跟随残差 ≤±半帧，无 genlock 物理下限，Watchout 同范式）。停止沿事件
    // 与轮询兜底共用（幂等：已停则无动作）。
    setIsPlaying(false);
    m_syncFollowing = false;
}

bool UniversePlaybackDataModel::syncApplyStartEdge(double sourcePosSec) {
    // 起播沿动作（事件与轮询兜底共用）：源位置超出本媒体时长时不起播
    // 定格待命（返回 false，调用方回退沿基准每拍重试，防止起播/EOF
    // 停止闪烁循环）
    if (m_duration > 0.0 && sourcePosSec >= m_duration - 0.05) {
        m_syncFollowing = false;
        return false;
    }
    // 起播=定格点直接续播（方案3 2026-12-09 owner 拍板）：正常暂停→恢复
    // 路径本地定格位与源位差 ≤沿发现延迟（v3 事件推送下≈0，轮询兜底
    // ≤40ms），直接起播零跳变；仅本地落后源超死区（首挂起播/源前跳
    // 重定位）或超前超采样窗+死区（源回退重定位）才显式 seekToSec
    if (std::abs(sourcePosSec - m_currentTimestampMs / 1000.0)
            > double(NodeDataTypes::kSyncSampleBudgetMs) / 1000.0
                + ((m_fps > 0.0) ? 1.0 / m_fps : m_syncDeadZoneSec)) {
        seekToSec(sourcePosSec);   // seekToSec 自带 qBound 时长钳界
    }
    setIsPlaying(true);
    m_syncFollowing = true;   // 源播放沿=无条件重新接管
    return true;
}

void UniversePlaybackDataModel::onSyncEdgeEvent(NodeDataTypes::SyncEdgeEvent ev)
{
    if (!m_syncSource) return;   // 事件在途期间源被拔：沿由拔线分支处理
    if (!m_syncWatchClock.isValid()) {
        m_syncWatchClock.start();
    }
    // 双通道去重：沿基准=m_syncGuard.lastPlaying（与轮询兜底共享）——
    // 事件先到=权威沿（处理后翻转基准，轮询同沿自动去重）；轮询先到=
    // 事件到时基准已翻转，幂等跳过
    const bool start = (ev.kind == NodeDataTypes::SyncEdgeEvent::Kind::Started);
    if (m_syncGuard.lastPlaying == start) return;
    m_syncGuard.tracking   = true;
    m_syncGuard.lastPlaying = start;
    m_syncGuard.lastVersion  = ev.version;    // 心跳基线同步（防静默窗误判）
    m_syncGuard.lastVersionMs = m_syncWatchClock.elapsed();
    if (start) {
        if (!syncApplyStartEdge(ev.positionSec)) {
            // 沿被拒（源位超媒体尾，EOF 待命）：回退沿基准，轮询每拍
            // 重发同沿——源位置回拉后能自动恢复跟随（与轮询路径同语义）
            m_syncGuard.lastPlaying = false;
        }
    } else {
        syncApplyStopEdge();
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

void UniversePlaybackDataModel::onSyncWatchTick()
{
    // 网格相位校正（先于采样处理）：把下次触发对齐到墙钟 40ms 公共网格——
    // 多从机同拍发现停止/失联，定格点互差 <5ms（协议头误差预算）
    m_syncWatcher->setInterval(static_cast<int>(NodeDataTypes::syncGridNextDelayMs(
        NodeDataTypes::kSyncSampleBudgetMs, QDateTime::currentMSecsSinceEpoch())));
    if (!m_syncSource) {
        return;
    }
    if (!m_syncWatchClock.isValid()) {
        m_syncWatchClock.start();
    }
    const SyncState snap = m_syncSource->read();
    // SyncData 协议语义 v3：SyncFollowGuard 沿转译（轮询=兜底，沿主路=
    // 沿事件推送 onSyncEdgeEvent；沿基准 lastPlaying 共享→天然去重）
    switch (m_syncGuard.feed(snap, m_syncWatchClock.elapsed())) {
    case NodeDataTypes::SyncFollowGuard::Event::Lost:
        // 失联（version 静默 >160ms / active=false）：仅跟随态停机
        // （本地接管态=用户手动走带，失联不打断）；【v3】原地定格零 seek
        // （外推拉齐锚退役——定格=本地最后渲染位，断流多走量 ≤静默窗
        // 160ms 为协议声明误差）
        if (m_syncFollowing && m_isPlaying) {
            setIsPlaying(false);
        }
        m_syncFollowing = false;
        return;
    case NodeDataTypes::SyncFollowGuard::Event::StopEdge:
        // 显式停止沿（轮询兜底）：原地定格零 seek（v3 语义，与事件路径
        // syncApplyStopEdge 同款幂等动作）
        syncApplyStopEdge();
        return;
    case NodeDataTypes::SyncFollowGuard::Event::StartEdge: {
        // 播放沿：恢复即同步（动作与事件路径共享，幂等）；沿被拒
        // （EOF 待命）时回退沿基准每拍重试
        if (!syncApplyStartEdge(m_syncSource->expectedNowSec())) {
            m_syncGuard.rewindLastPlaying();
        }
        return;
    }
    case NodeDataTypes::SyncFollowGuard::Event::None:
    default:
        break;
    }
    // 稳态：接管象限——源态与本地态不一致 = 本地用户意志优先（不拽不拖）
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
