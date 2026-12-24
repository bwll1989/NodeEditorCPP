#pragma once
#include "QtNodes/NodeDelegateModel"
#include <QtCore/QObject>
#include <QCoreApplication>
#include <iostream>
#include <QPushButton>
#include "Common/DataTypes/NodeDataList.hpp"
#include "AudioDecoderInterface.hpp"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <memory>

#include "QtNodes/Definitions"

#include "QTimer"
#include <QElapsedTimer>
#include <QPointer>
#include "AudioDecoder.hpp"
#include "QThread"
#include <QtConcurrent/QtConcurrentRun>
#include <QFutureWatcher>
#include "Common/AppConfig/ConfigManager.h"
#include "Common/AppConfig/ConstantDefines.h"
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/Sync/SyncFollowerAdapter.h"
#include "Common/DataTypes/Sync/SyncChannelRegistry.h"
#include "Common/Devices/TimestampGenerator/TimestampGenerator.hpp"
#include <cmath>
#include "StatusContainer/GlobalEventBus.hpp"
#include "AudioPeakDecoder.hpp"
#include "Elements/AudioWaveformWidget/AudioWaveformPeaks.hpp"

using namespace std;
using QtNodes::NodeData;
using QtNodes::NodeDataType;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using QtNodes::NodeId;
using QtNodes::NodeRole;

using namespace NodeDataTypes;

struct GlobalEvent;

namespace Nodes
{
    class AudioDecoderDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(QString file READ filePathProperty WRITE setFilePathProperty NOTIFY filePathChanged)
        Q_PROPERTY(bool loop READ loopProperty WRITE setLoopProperty NOTIFY loopChanged)
        Q_PROPERTY(double volume READ volumeProperty WRITE setVolumeProperty NOTIFY volumeChanged)
        Q_PROPERTY(bool playing READ playingProperty WRITE setPlayingProperty NOTIFY playingChanged)
        Q_PROPERTY(double progress READ progressProperty NOTIFY progressChanged)
    public:
        /**
       * @brief 构造函数，初始化音频解码Node，支持动态多通道分离输出
       */
        AudioDecoderDataModel(){
            InPortCount = 4;
            OutPortCount = 3;  // 0..N-2 = 声道输出（AudioData），末端口 = SYNC 同步发布（对齐 VideoDecoder）
            CaptionVisible = true;
            Caption = "Audio Decoder";
            WidgetEmbeddable = false;
            Resizable = true;
            PortEditable = true;

            // 主机侧：创建发布状态并交给解码器（播放线程每切片写入播放头）
            m_syncPublisher = std::make_shared<SyncSharedState>(QStringLiteral("AudioDecoder"));
            player->setSyncPublisher(m_syncPublisher);

            // 从机侧：【v2 Clocked 伺服从机】订阅外部同步源通道，决策（命令去重/
            // 失联守卫/伺服律）全在 SyncFollowerBase，本节点只装配四命令动作；
            // 位置纠偏不再在解码线程内联（v1 pollSyncTarget/expectedNowSec 退役）。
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
                    auto* gen = TimestampGenerator::getInstance();
                    const double fps = (gen && gen->getFrameRate() > 0.0)
                        ? double(gen->getFrameRate()) : 25.0;
                    dm.framesPerSec = fps;
                    dm.periodSec    = 0.0;
                    // 【latencySec 申报】从机自身输出延迟：解码切片按
                    // timestamp = ++lastTimestamp_ + FIXED_DELAY_FRAMES 节拍推进
                    //（AudioDecoder.cpp 切片发射处；播放线程等全局钟追平
                    // lastTimestamp_ 才发下一片）——可听位恒滞后引擎写入位一个
                    // FIXED_DELAY_FRAMES(5) 帧解码缓冲（25fps 下 200ms）。
                    dm.latencySec = double(AppConfigs::FIXED_DELAY_FRAMES) / fps;
                    return dm;
                });

            // 【v2 resolve 落空重试拍】源 v1 快照未 write 过时 SyncAutoBridge 尚未
            // 建通道（通道只在 write/setActive/析构咽喉点 ensure）——连线事件拍
            // resolve 落空不能锁死：本 timer 40ms 重试，源首写后收敛即停。
            m_syncRetryTimer = new QTimer(this);
            m_syncRetryTimer->setInterval(40);
            connect(m_syncRetryTimer, &QTimer::timeout,
                    this, &AudioDecoderDataModel::retrySyncAttach);

            // 初始化波形异步解码 watcher（生命周期随节点，析构时自动取消等待）
            m_peakWatcher.reset(new QFutureWatcher<std::shared_ptr<AudioWaveformPeaks>>());
            connect(m_peakWatcher.data(), &QFutureWatcherBase::finished,
                    this, &AudioDecoderDataModel::onPeakDecodingFinished, Qt::DirectConnection);

            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "file";
                b.control = widget->fileSelectComboBox;
                AbstractDelegateModel::registerExternalBinding("/file", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "volume";
                b.control = widget->volumeSlider;
                AbstractDelegateModel::registerExternalBinding("/volume", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "loop";
                b.control = widget->loopCheckBox;
                AbstractDelegateModel::registerExternalBinding("/loop", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "playing";
                b.control = widget->playButton;
                AbstractDelegateModel::registerExternalBinding("/play", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "progress";
                AbstractDelegateModel::registerExternalBinding("/progress", this, b);
            }

            connect(widget->fileSelectComboBox, &SelectorComboBox::textChanged,
                    this, &AudioDecoderDataModel::setFilePathProperty, Qt::QueuedConnection);
            connect(this, &AudioDecoderDataModel::filePathChanged, this, [this](const QString&){
                {
                    QSignalBlocker blocker(widget->fileSelectComboBox);
                    widget->fileSelectComboBox->setText(m_filePath);
                }
                widget->waveformWidget->setPlayheadSec(-1.0);
                if (!m_filePath.isEmpty()) {
                    if (player->getPlaying()) {
                        player->stopPlay();
                    }
                    auto res = player->initializeFFmpeg(AppConstants::MEDIA_LIBRARY_STORAGE_DIR + "/" + m_filePath);
                    if (!res) {
                        isReady = false;
                        widget->waveformWidget->setPeaks(nullptr);
                        widget->waveformWidget->setDurationSec(0.0);
                        widget->waveformWidget->setPlaceholderText(QStringLiteral("Audio init failed"));
                        return;
                    }
                    isReady = true;
                    // 根据 FFmpeg 初始化返回的实际时长，先立即生成 demo 占位波形（解码真波形期间用户能看到轮廓 + 进度）
                    rebuildDemoWaveformFromJson(res);
                    if (res->contains(QStringLiteral("duration"))) {
                        widget->waveformWidget->setDurationSec(res->value(QStringLiteral("duration")).toDouble());
                    }
                    // 异步解码真正的波形（命中缓存直接秒返回）
                    startPeakDecodingForPath(AppConstants::MEDIA_LIBRARY_STORAGE_DIR + QStringLiteral("/") + m_filePath);
                } else {
                    isReady = false;
                    widget->waveformWidget->setPeaks(nullptr);
                    widget->waveformWidget->setDurationSec(0.0);
                    widget->waveformWidget->setPlaceholderText(QStringLiteral("Select an audio file first"));
                    // 换空文件时取消正在进行的解码，避免回调把旧 peaks 写回来
                    abortPeakDecoding();
                }
            });

            connect(widget->volumeSlider, &FloatDragValueWidget::valueChanged,
                    this, &AudioDecoderDataModel::setVolumeProperty, Qt::QueuedConnection);
            connect(this, &AudioDecoderDataModel::volumeChanged, this, [this](double){
                {
                    QSignalBlocker blocker(widget->volumeSlider);
                    widget->volumeSlider->setValue(m_volume);
                }
                player->setVolume(m_volume);
            });

            connect(widget->loopCheckBox, &QCheckBox::toggled,
                    this, &AudioDecoderDataModel::setLoopProperty, Qt::QueuedConnection);
            connect(this, &AudioDecoderDataModel::loopChanged, this, [this](bool){
                {
                    QSignalBlocker blocker(widget->loopCheckBox);
                    widget->loopCheckBox->setChecked(m_loop);
                }
                player->setLooping(m_loop);
            });

            // 走带三分（2026-12-09 与 TimeLine/Curve 对齐）：播放/暂停 toggle + 独立停止（归零）
            connect(widget->playButton, &QPushButton::toggled, this, [this](bool checked) {
                if (checked) {
                    setPlayingProperty(true);
                } else {
                    pausePlayback();   // 播放中点按钮=暂停定格（不归零）
                }
            }, Qt::QueuedConnection);
            connect(widget->stopButton, &QPushButton::clicked,
                    this, &AudioDecoderDataModel::stopAudio, Qt::QueuedConnection);
            connect(this, &AudioDecoderDataModel::playingChanged, this, [this](bool playing){
                {
                    QSignalBlocker blocker(widget->playButton);
                    // 避免 autoExclusive 导致无法取消勾选
                    widget->playButton->setAutoExclusive(false);
                    widget->playButton->setChecked(playing);
                    widget->playButton->setText(playing
                        ? QStringLiteral("Pause")
                        : QStringLiteral("Play"));
                }
                // EOF 复位只同步属性/按钮，避免再次 stopPlay 与线程 wait 纠缠
                if (m_suppressPlaySideEffects) {
                    return;
                }
                if (playing) {
                    if (!isReady) {
                        return;
                    }
                    // 保留拖拽定位的起点，避免 stopPlay 把它清零
                    player->stopPlay(/*resetPosition=*/false);
                    player->startPlay();
                } else {
                    player->stopPlay(/*resetPosition=*/true);
                    onPlaybackProgress(0, player->durationSec() > 0.0 ? player->durationSec() : 1.0);
                }
            });

            connect(widget->waveformWidget, &AudioWaveformWidget::seekRequested,
                    this, [this](double sec, bool /*dragging*/) {
                if (!isReady) {
                    return;
                }
                player->seekTo(sec);
                const double total = widget->waveformWidget->durationSec();
                if (total > 0.0) {
                    const double p = qBound(0.0, sec / total, 1.0);
                    if (std::fabs(p - m_progress) >= 5e-5) {
                        m_progress = p;
                        Q_EMIT progressChanged(m_progress);
                    }
                }
                // 未播放时只更新播放头；播放中由 decoder 的 progress 继续刷新
                if (!m_playing && widget->waveformWidget) {
                    widget->waveformWidget->setPlayheadSec(sec);
                }
            }, Qt::QueuedConnection);

            connect(player.get(), &AudioDecoder::playbackProgress,
                    this, &AudioDecoderDataModel::onPlaybackProgress, Qt::QueuedConnection);
            // 【v2 伺服新鲜位挂点】引擎每固定切片（≈40ms）广播实时位——committed
            // 上报专用主通道。此前唯一通道是 0.1s 节流的 playbackProgress：
            // committed 每 100ms 才步进一次，err=源连续外推−committed 呈锯齿，
            // 约半数时间超 2 帧(80ms) Seek 阈值 → Seek 每 200ms 全量 flush
            // （清 PCM 环形缓冲+重锚）= 节奏性顿挫（2026-12-12 实测回归，根因
            // =598f5fd8 迁移把伺服基准挂在了 UI 节流通道上）。新鲜位上报后
            // committed 滞后 ≤1 帧，err 恒落 Slew/保持带（引擎无微步原语=自然
            // 静默），Seek 只剩真实大偏差（拖动/Locate 丢命令兜底）才触发。
            connect(player.get(), &AudioDecoder::enginePositionChanged,
                    this, &AudioDecoderDataModel::onSyncEnginePosition, Qt::QueuedConnection);
            // 播放自然结束：强制复位按钮/进度（不依赖 setPlayingProperty 的 early-return）
            connect(player.get(), &AudioDecoder::playbackFinished,
                    this, [this]() {
                // 【v2】跟随中自然 EOF：定格待命（脱离跟随，committed 属主权转
                // 本地；源 Play/Locate 命令或 term 变更经白名单/隐式重置自动重跟。
                // v1「回退沿基准每拍重试」退役——源纯位置回拉（无命令）不再
                // 自动恢复，等待下一条命令）
                if (m_follower && m_follower->isFollowing()) {
                    m_follower->suspendFollowing();
                }
                m_playing = false;
                m_progress = 0.0;
                {
                    QSignalBlocker blocker(widget->playButton);
                    widget->playButton->setAutoExclusive(false);
                    widget->playButton->setChecked(false);
                    widget->playButton->setText(QStringLiteral("Play"));
                }
                if (widget->waveformWidget) {
                    widget->waveformWidget->setPlayheadSec(0.0);
                }
                Q_EMIT progressChanged(0.0);
                // 清理缓冲并复位起点（此时解码线程多半已退出或正在收尾）
                player->stopPlay(/*resetPosition=*/true);
                // 仅通知属性/OSC，跳过 playingChanged 里的二次 stop/start
                m_suppressPlaySideEffects = true;
                Q_EMIT playingChanged(false);
                m_suppressPlaySideEffects = false;
            }, Qt::QueuedConnection);
        }

        /**
         * @brief 析构函数，释放资源（停播 + 结束/忽略波形解码回调）
         */
        ~AudioDecoderDataModel(){
            // v2 从机退订先于成员析构（通道连接先于 follower 释放）；重试拍先停
            if (m_syncRetryTimer) {
                m_syncRetryTimer->stop();
            }
            if (m_follower) {
                m_follower->detach();
            }
            abortPeakDecoding();
            if (m_peakWatcher) {
                // 析构时若 watcher 还在跑，断开 finished 信号避免回调到已销毁 this
                QObject::disconnect(m_peakWatcher.data(), nullptr, this, nullptr);
            }
            if (player->getPlaying()){
                player->stopPlay();
            }
        }

        /**
     * @brief 获取端口标题
     * @param portType 端口类型（输入/输出）
     * @param portIndex 端口索引
     * @return 端口标题字符串
     */
        NodeDataType dataType(PortType portType, PortIndex portIndex) const override
        {
            switch (portType) {
            case PortType::In:
                return (portIndex == 3) ? SyncData().type() : VariableData().type();
            case PortType::Out:
                // 末端口 = SYNC 发布（相对 OutPortCount 定位，对齐 VideoDecoder）：
                // 手工增删端口只作用于中间的 AudioData 声道口，SYNC 恒居末位
                return (portIndex + 1 >= OutPortCount) ? SyncData().type() : AudioData().type();
            case PortType::None:
                break;
            }

            return VariableData().type();
        }

        /**
         * @brief 获取指定端口的输出数据（建立连接时调用）
         * @param port 端口索引 (0-N对应不同声道)
         * @return 包含共享环形缓冲区的音频数据
         */
        std::shared_ptr<NodeData> outData(PortIndex port) override
        {
            // SYNC 发布端口（末端口，相对 OutPortCount 定位）：输出共享同步状态句柄（主机角色）
            if (port + 1 >= OutPortCount) {
                return std::make_shared<SyncData>(m_syncPublisher);
            }

            // 创建新的AudioData并设置共享环形缓冲区（声道口 0..OutPortCount-2，声道号=端口下标）
            auto audioData = std::make_shared<AudioData>();
            audioData->setSharedAudioBuffer(player->getAudioBuffer(port));

            return audioData;

        }


        QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
        {
            switch(portType)
            {
            case PortType::In:
                switch(portIndex)
                {
                case 0:
                    return "PLAY";
                case 1:
                    return "LOOP";
                case 2:
                    return "GAIN";
                case 3:
                    return "SYNC";
                default:
                    return "";
                }
            case PortType::Out:
                    return (portIndex + 1 >= OutPortCount) ? QStringLiteral("SYNC")
                                            : QStringLiteral("CH ") + QString::number(portIndex);
            default:
                return "";
            }


        }
        /**
         * @brief 设置端口输入
         * @param data 输入数据
         * @param portIndex 端口索引
         */
        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            switch (portIndex) {
            case 0: {
                    auto d = std::dynamic_pointer_cast<VariableData>(data);
                    if (d != nullptr) {
                        setPlayingProperty(d->asBool());
                    }
                    return;
            }

            case 1:{
                    auto d = std::dynamic_pointer_cast<VariableData>(data);
                    if (d != nullptr) {
                        setLoopProperty(d->asBool());
                    }
                    return;
            }
            case 2:{
                    auto d = std::dynamic_pointer_cast<VariableData>(data);
                    if (d != nullptr) {
                        setVolumeProperty(d->asNumber());
                    }
                    return;
            }
            case 3:{
                    // SYNC 输入：【v2 从机】连线即经 SyncChannelRegistry 解析 v2 通道
                    //（源侧桥已下沉至 DataTypes SyncSharedState::write 咽喉点自动
                    // 转写 SyncAutoBridge）；从机按源实例地址（指针键控）resolve。
                    // 断线（data == nullptr）detach——跟随中在播先原地定格零 seek
                    // （pausePlayback 无参=定格本地最后回调位置，先停后清源）；
                    // 本地接管态（!following，源停后用户手动走带中）拔线不打断。
                    auto sd = std::dynamic_pointer_cast<SyncData>(data);
                    auto v1Source = sd ? sd->getSharedState() : nullptr;
                    if (!v1Source && m_follower && m_follower->isFollowing() && m_playing) {
                        pausePlayback();
                    }
                    m_syncSource = v1Source;   // 重试基准（拔线清空）
                    m_syncRetryTimer->stop();
                    if (m_follower) {
                        m_follower->detach();
                        if (v1Source) {
                            if (auto channel = NodeDataTypes::syncv2::SyncChannelRegistry::instance()
                                                   .resolve(v1Source.get())) {
                                m_follower->attach(channel);
                                player->setFollowerLinked(true);
                            } else {
                                // 源尚未 write 过（桥未建通道）：不锁死，40ms 重试至
                                // 源首写后 resolve 成功收敛（防连线早于源首写的窗口）
                                m_syncRetryTimer->start();
                            }
                        } else {
                            player->setFollowerLinked(false);
                        }
                    }
                    return;
            }
            }
        }

        QWidget *embeddedWidget() override
        {

            return widget;
        }

        /**
     * @brief 保存节点状态
     */
        QJsonObject save() const override
        {
            QJsonObject values;
            values["filePath"] = toMediaRelative(m_filePath);
            values["isLoop"] = loopProperty();
            values["volume"] = volumeProperty();
            values["play"] = m_playing;

            QJsonObject modelJson = NodeDelegateModel::save();
            modelJson["values"] = values;
            return modelJson;
        }

        /**
     * @brief 加载节点状态
     */
        void load(const QJsonObject &p) override
        {
            NodeDelegateModel::load(p);

            QJsonObject values;
            const QJsonValue vv = p.value("values");
            if (vv.isObject()) {
                values = vv.toObject();
            } else {
                values = p;
            }

            bool shouldPlay = false;
            if (values.contains(QStringLiteral("play"))) {
                shouldPlay = values[QStringLiteral("play")].toBool();
            }

            if (values.contains(QStringLiteral("isLoop"))) {
                setLoopProperty(values[QStringLiteral("isLoop")].toBool());
            }

            if (values.contains(QStringLiteral("volume"))) {
                setVolumeProperty(values[QStringLiteral("volume")].toDouble());
            }

            const QString savedFile = toMediaRelative(values.value(QStringLiteral("filePath")).toString());
            if (!savedFile.isEmpty() && savedFile != m_filePath) {
                m_playing = false;
                setFilePathProperty(savedFile);
            } else if (!savedFile.isEmpty() && !isReady) {
                m_playing = false;
                m_filePath = savedFile;
                {
                    QSignalBlocker blocker(widget->fileSelectComboBox);
                    widget->fileSelectComboBox->setText(m_filePath);
                }
                if (player->getPlaying()) {
                    player->stopPlay();
                }
                widget->waveformWidget->setPlayheadSec(-1.0);
                const QString absPath = AppConstants::MEDIA_LIBRARY_STORAGE_DIR + QStringLiteral("/") + m_filePath;
                const auto res = player->initializeFFmpeg(absPath);
                isReady = res != nullptr;
                if (isReady) {
                    rebuildDemoWaveformFromJson(res);
                    startPeakDecodingForPath(absPath);
                } else {
                    widget->waveformWidget->setPeaks(nullptr);
                    widget->waveformWidget->setPlaceholderText(QStringLiteral("Audio init failed"));
                }
            }

            const auto applyPlayState = [this, shouldPlay]() {
                if (shouldPlay && isReady) {
                    m_playing = false;
                    playAudio();
                } else {
                    stopAudio();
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

    public slots:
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
            player->setFollowerLinked(true);
            m_syncRetryTimer->stop();
        }

        /**
         * 【v2 本地接管语义】（12-08 象限，对齐主 Timeline）：
         * - 本地起播：脱离跟随（suspend）——命令消费暂停但水位照常推进，
         *   源 Play 沿经白名单自动重新跟随（本地播放中源恢复=重跟）；
         * - 本地停/暂停：源播放中=脱离（suspend，防伺服把用户拽回源位）；
         *   源暂停中=回归对齐（resume，下拍首见活跃源再同步）。
         * sync 命令路径经 m_syncCmdGuard 守卫抑制（防 Play 命令自挂起）。
         */
        void syncTakeoverOnLocalTransport(bool playing) {
            if (!m_follower || m_syncCmdGuard) {
                return;
            }
            if (playing) {
                m_follower->suspendFollowing();
                return;
            }
            bool srcPlaying = false;
            if (m_syncSource) {
                const auto st = m_syncSource->read();
                srcPlaying = st.active && st.playing;
            }
            if (m_follower->isFollowing() && srcPlaying) {
                m_follower->suspendFollowing();
            } else {
                m_follower->resumeFollowing();
            }
        }

        /**
         * 【v2 Clocked 从机四命令动作】（经 SyncFollowerAdapter 装配，决策在基类）：
         * - applySyncPlay：EOF 待命守卫（恢复点超媒体时长-50ms 拒收，基类重试
         *   状态机等源回拉 Locate）→ committed==恢复点直接起播（零定位零跳变）
         *   → 否则 seekTo 定位后起播（忠实，非回跳）。
         * - applySyncStop：pausePlayback 原地定格（stopPlayLight µs 级，不归零）
         *   + 冻结位与命令权威位差 >1 帧（40ms）才显式 seekTo 对齐（防御）。
         * - applySyncLocate：seekTo 忠实跳（唯一无 Play 的位置突变来源）。
         * - applySyncCorrection：Audio 引擎无微步原语（无变速、无切片级跳读；
         *   位置改变唯一通道=pendingSeek 全量 seek+flush）——Slew/Step 按裁决
         *   降级「等下拍」不动作（微档经 seek 通道执行会因进度回调队列延迟
         *   committed 滞后 0~100ms 自激成 seek 风暴）；仅 Seek 档（|err|>2 帧
         *   =80ms，基类限频 ≥200ms）执行硬拉。
         * 面板读数 = 解码播放头（onPlaybackProgress → reportEnginePosition
         * 回报基类 committed，三位一体）。
         */
        NodeDataTypes::syncv2::expected<void, NodeDataTypes::syncv2::Refusal>
        applySyncPlay(const NodeDataTypes::syncv2::SyncCommand& cmd) {
            if (!isReady) {
                return NodeDataTypes::syncv2::unexpected(
                    NodeDataTypes::syncv2::Refusal::EngineBusy);
            }
            const double dur = player->durationSec();
            if (dur > 0.0 && cmd.positionSec >= dur - 0.05) {
                // 源位置已超出本媒体时长：拒收待命（基类重试状态机接管，等 Locate）
                return NodeDataTypes::syncv2::unexpected(
                    NodeDataTypes::syncv2::Refusal::EofStandby);
            }
            // 命令路径触发本地走带：置守卫抑制接管判定（防 Play 自挂起）
            m_syncCmdGuard = true;
            const bool zeroSeek = m_follower
                && qFuzzyCompare(m_follower->committedSec() + 1.0, cmd.positionSec + 1.0);
            if (!zeroSeek) {
                player->seekTo(cmd.positionSec);   // 未播放态记起点；播放中 pendingSeek 通道
            }
            setPlayingProperty(true);   // 定格点续播：零定位零跳变
            m_syncCmdGuard = false;
            return {};
        }

        /** Stop：定格不归零（复用 pausePlayback 本体）；>1 帧防御性对齐 */
        void applySyncStop(const NodeDataTypes::syncv2::SyncCommand& cmd) {
            m_syncCmdGuard = true;
            pausePlayback();
            m_syncCmdGuard = false;
            const double total = player->durationSec();
            const double frozen = (total > 0.0) ? m_progress * total : 0.0;
            // 差 ≤1 帧（40ms）只认本地冻结位不动解码（Stop 权威位与本地
            // 冻结位本应 ≤1 帧，此为防御对齐）
            if (std::fabs(cmd.positionSec - frozen) > 0.04) {
                player->seekTo(cmd.positionSec);
                if (widget && widget->waveformWidget) {
                    widget->waveformWidget->setPlayheadSec(cmd.positionSec);
                }
            }
        }

        /** Locate：忠实跳到新位（唯一无 Play 的位置突变来源） */
        void applySyncLocate(const NodeDataTypes::syncv2::SyncCommand& cmd) {
            player->seekTo(cmd.positionSec);
            // 未播放时解码回调不来：显式刷新播放头与进度（对齐 seekRequested 路径）
            if (!m_playing && widget && widget->waveformWidget) {
                widget->waveformWidget->setPlayheadSec(cmd.positionSec);
                const double total = widget->waveformWidget->durationSec();
                if (total > 0.0) {
                    const double p = qBound(0.0, cmd.positionSec / total, 1.0);
                    if (std::fabs(p - m_progress) >= 5e-5) {
                        m_progress = p;
                        Q_EMIT progressChanged(m_progress);
                    }
                }
            }
        }

        /**
         * 纠偏动作（决策在基类伺服律）：Audio 引擎无微步原语——Slew/Step
         * 降级「等下拍」（不动作，等漂移自然进 Seek 档或收敛）；Seek 硬拉
         * （基类已限频 ≥200ms）。
         */
        void applySyncCorrection(double errSec, NodeDataTypes::syncv2::SyncFollowerBase::Correct how) {
            if (!m_follower || how == NodeDataTypes::syncv2::SyncFollowerBase::Correct::None) {
                return;
            }
            if (how != NodeDataTypes::syncv2::SyncFollowerBase::Correct::Seek) {
                return;   // Slew/Step 降级：等下拍（见类注释，防微差 seek 风暴）
            }
            // 【无操作守卫（镜像主 Timeline TimelineSyncFollower，2026-12-12
            // 顿挫回归修复）】引擎已在目标 1 帧内 = 只是 committed 陈旧（UI
            // 进度 0.1s 节流队列滞后），跳过防音频重锚风暴——seekTo=pendingSeek
            // 全量 flush+清 PCM 环形缓冲，每次落地=内容硬跳+重锚 dropout。
            auto* gen = TimestampGenerator::getInstance();
            const double fps = (gen && gen->getFrameRate() > 0.0)
                ? double(gen->getFrameRate()) : 25.0;
            const double targetSec = m_follower->committedSec() + errSec;
            if (m_hasSyncPos
                && std::fabs(targetSec - m_lastSyncPos) <= 1.0 / fps) {
                return;
            }
            player->seekTo(targetSec);
        }

        /**
         * 【v2 Clocked 挂点】引擎位上报统一步骤（onPlaybackProgress 与
         * onSyncEnginePosition 共用）：跟随中倒退拒报（防回跳守卫断言，
         * 伺服期收敛靠源位逼近不回拉）；接管态（!following）任意方向合法。
         * 同时缓存最近引擎位（m_lastSyncPos）供 applySyncCorrection 无操作
         * 守卫取用（判定「引擎已在目标 1 帧内」防 committed 陈旧重复 flush）。
         */
        void reportFollowerPosition(double sec) {
            m_lastSyncPos = sec;
            m_hasSyncPos = true;
            if (m_follower) {
                if (!m_follower->isFollowing()
                    || sec >= m_follower->committedSec()) {
                    m_follower->reportEnginePosition(sec);
                }
            }
        }

        /**
         * 【v2 伺服新鲜位主通道】enginePositionChanged（每固定切片≈40ms，
         * 解码线程 Queued）：committed 新鲜度主通道。0.1s 节流的
         * playbackProgress 只余 UI 职责——曾因 committed 锯齿滞后超 2 帧
         * Seek 阈值导致 Seek 每 200ms 全量 flush 的节奏性顿挫（回归修复）。
         */
        void onSyncEnginePosition(double sec) {
            reportFollowerPosition(sec);
        }

        /**
         * 函数级注释：接收解码器播放进度，同步到波形播放头与 progress 属性
         *  1. progress 属性：按 0.005% 粒度变化判断是否 emit，降低下游压力
         *  2. 波形播放头/右下角时间文本：无条件调用 setPlayheadSec(currentSec)，
         *     由 Widget 内部判断"播放头像素位置或时间文本是否变化"再决定是否重绘，
         *     解决"文字刷新不及时"(旧实现被 progress 百分位阈值挡住)
         */
        void onPlaybackProgress(double currentSec, double totalSec) {
            // 【v2 Clocked 挂点】引擎积分位上报：committed 三位一体推进（面板
            // 读数=恢复起播点=伺服基准）。跟随中倒退拒报（防回跳守卫断言，
            // 伺服期收敛靠源位逼近不回拉）；接管态（!following）任意方向合法。
            reportFollowerPosition(currentSec);
            const double p = (totalSec > 0.0) ? qBound(0.0, currentSec / totalSec, 1.0) : 0.0;
            // 注意：局部变量名不能叫 progressChanged，否则和同名 signal 冲突，触发 C2064 "项不会计算为接受 1 个参数的函数"
            const bool needEmitProgress = std::fabs(p - m_progress) >= 5e-5;
            if (needEmitProgress) {
                m_progress = p;
                Q_EMIT progressChanged(m_progress);
            }
            // 没有 peaks 也要刷新时间文本(右下角显示 cur/total)，所以不用 isValid 门槛
            if (widget && widget->waveformWidget) {
                widget->waveformWidget->setPlayheadSec(currentSec);
            }
        }

        /**
         * 选则音频文件
         */
        void select_audio_file(QString fileName)
        {
            if(fileName!="")
            {
                setFilePathProperty(fileName);
            }

        }

        /**
         * 播放音频
         */
        void playAudio() {
            setPlayingProperty(true);
        }
        /**
         * 停止播放
         */
        void stopAudio(){
            setPlayingProperty(false);
        }
        /**
         * @brief 音量改变槽函数
         * @param value 音量值 (0-100)
         */
        void onVolumeChanged(double value) {
            setVolumeProperty(value);
        }

        /**
         * @brief 循环播放切换槽函数
         * @param checked 是否启用循环播放
         */
        void onLoopToggled(bool checked) {
            setLoopProperty(checked);
            qDebug() << "loop playback:" << (checked ? "enabled" : "disabled");
        }

        QString filePathProperty() const
        {
            return m_filePath;
        }

        static QString toMediaRelative(const QString& path)
        {
            const QString trimmed = QDir::cleanPath(path.trimmed());
            if (trimmed.isEmpty() || !QFileInfo(trimmed).isAbsolute()) {
                return trimmed;
            }
            const QString root = QDir(AppConstants::MEDIA_LIBRARY_STORAGE_DIR).absolutePath();
            const QString relative = QDir(root).relativeFilePath(trimmed);
            if (relative.startsWith(QLatin1String("..")) || QFileInfo(relative).isAbsolute()) {
                return QFileInfo(trimmed).fileName();
            }
            return relative;
        }

        /**
         * 函数级注释：获取播放进度属性（0.0~1.0）
         */
        double progressProperty() const
        {
            return m_progress;
        }

        void setFilePathProperty(const QString& relative)
        {
            const QString trimmed = toMediaRelative(relative);
            if (trimmed == m_filePath) {
                return;
            }
            m_filePath = trimmed;
            Q_EMIT filePathChanged(trimmed);
        }

        bool loopProperty() const
        {
            return m_loop;
        }

        void setLoopProperty(bool loop)
        {
            if (loop == m_loop) {
                return;
            }
            m_loop = loop;
            Q_EMIT loopChanged(loop);
        }

        double volumeProperty() const
        {
            return m_volume;
        }

        void setVolumeProperty(double value)
        {
            if (qFuzzyCompare(value + 1.0, m_volume + 1.0)) {
                return;
            }
            m_volume = value;
            Q_EMIT volumeChanged(value);
        }

        /**
         * @brief 获取当前播放状态属性
         * @return true 为正在播放，false 为停止
         */
        bool playingProperty() const
        {
            return m_playing;
        }

        /**
         * @brief 暂停播放（走带三分语义，2026-12-09 与 TimeLine/Curve 对齐）
         * 定格当前位置不归零：解码线程停推但起点记到暂停处，恢复播放从暂停点续播。
         * sync 停止沿/失联/拔线停机走此路径（v3 原地定格，不跳回 0）。
         * suppress 闸门复用：playingChanged 只做按钮回弹与属性/OSC 同步，
         * 跳过 lambda 里的二次 stop/start（那会走归零路径）。
         */
        void pausePlayback()
        {
            if (!m_playing) {
                return;
            }
            // 【v2 接管语义】本地暂停入口：源播放中脱离跟随，源暂停中回归对齐
            // （sync 命令路径经 m_syncCmdGuard 守卫抑制）
            syncTakeoverOnLocalTransport(false);
            // v3 轻量定格（2026-12-09）：锁内置停+记账，µs 级返回，
            // 不 wait 不 flush 不回卷——沿事件串行链不再被线程收尾
            // 阻塞（消除多从机定格互差的 GUI 队列排队项 80-120ms）。
            // m_progress 为最后回调值（误差<一个回调周期），缓冲内
            // 音频自然放完静音；stopPlayLight 内部已定格发布
            const double total = player->durationSec();
            const double pos = (total > 0.0) ? m_progress * total : 0.0;
            player->stopPlayLight(pos);
            m_playing = false;
            m_suppressPlaySideEffects = true;
            Q_EMIT playingChanged(false);
            m_suppressPlaySideEffects = false;
            // 拉齐后无新解码回调，波形播放头显式刷新到定格位置
            if (widget && widget->waveformWidget) {
                widget->waveformWidget->setPlayheadSec(pos);
            }
        }

        /**
         * @brief 设置播放状态属性
         * @param playing true 开始播放，false 停止播放（归零回起点）
         * 注意：本函数 false 分支=停止归零（与 TimeLine onStopPlay 一致）；
         * 暂停（定格当前位置）走 pausePlayback()。
         */
        void setPlayingProperty(bool playing)
        {
            if (playing == m_playing) {
                return;
            }
            if (playing && !isReady) {
                return;
            }
            // 【v2 接管语义】本地走带入口（PLAY 端口/按钮/OSC /play）：用户意志
            // 优先——本地起播脱离跟随（源 Play 沿白名单自动重跟），本地停止按
            // 源态分派（sync 命令路径经 m_syncCmdGuard 守卫抑制）
            syncTakeoverOnLocalTransport(playing);
            m_playing = playing;
            if (!m_playing) {
                if (!qFuzzyCompare(0.0 + 1.0, m_progress + 1.0)) {
                    m_progress = 0.0;
                    Q_EMIT progressChanged(m_progress);
                }
                // 停止时把波形播放头归零（回到 0 秒位置，波形总时长仍在）
                widget->waveformWidget->setPlayheadSec(0.0);
            }
            Q_EMIT playingChanged(playing);
        }

    signals:
        void filePathChanged(const QString& path);
        void loopChanged(bool loop);
        void volumeChanged(double volume);
        void playingChanged(bool playing);
        void progressChanged(double progress);

    protected:
        void afterModelReady() override
        {
            GlobalEventBus::instance()->subscribe(
                makeFullOscAddress("/file"),
                this,
                SLOT(onGlobalEvent(GlobalEvent))
            );
            GlobalEventBus::instance()->subscribe(
                makeFullOscAddress("/loop"),
                this,
                SLOT(onGlobalEvent(GlobalEvent))
            );
            GlobalEventBus::instance()->subscribe(
                makeFullOscAddress("/volume"),
                this,
                SLOT(onGlobalEvent(GlobalEvent))
            );
            GlobalEventBus::instance()->subscribe(
                makeFullOscAddress("/play"),
                this,
                SLOT(onGlobalEvent(GlobalEvent))
            );
        }

    private Q_SLOTS:
        void onGlobalEvent(const GlobalEvent& ev)
        {
            if (ev.kind != GlobalEventKind::Command) {
                return;
            }
            const QString addrFile = makeFullOscAddress("/file");
            const QString addrLoop = makeFullOscAddress("/loop");
            const QString addrVolume = makeFullOscAddress("/volume");
            const QString addrPlay = makeFullOscAddress("/play");
            const QString addrStop = makeFullOscAddress("/stop");

            if (ev.address == addrFile) {
                setFilePathProperty(ev.payload.toString());
            } else if (ev.address == addrLoop) {
                setLoopProperty(ev.payload.toBool());
            } else if (ev.address == addrVolume) {
                setVolumeProperty(ev.payload.toDouble());
            } else if (ev.address == addrPlay) {
                if (ev.payload.toBool()) {
                    setPlayingProperty(true);
                } else {
                    pausePlayback();   // /play false=暂停定格（本节点无 /pause 口，此为唯一暂停途径）
                }
            } else if (ev.address == addrStop) {
                if (ev.payload.toBool()) {
                    setPlayingProperty(false);   // /stop=停止归零（与 TimeLine onStopPlay 一致）
                }
            }
        }

        /**
         * 函数级注释：异步解码 watcher 完成回调，把 peaks 写入 waveformWidget；失败回退到 demo 占位
         */
        void onPeakDecodingFinished()
        {
            if (!m_peakWatcher) return;
            std::shared_ptr<AudioWaveformPeaks> peaks;
            try {
                peaks = m_peakWatcher->result();
            } catch (...) {
                peaks = nullptr;
            }
            const QString path = m_peakDecodingPath;
            m_peakDecodingPath.clear();
            // ABA 保护：解码期间如果用户切到别的文件，不要把旧结果覆盖回来
            const QString currentAbs = AppConstants::MEDIA_LIBRARY_STORAGE_DIR + QStringLiteral("/") + m_filePath;
            if (m_filePath.isEmpty() || QFileInfo(path) != QFileInfo(currentAbs)) {
                return;
            }
            if (peaks && peaks->isValid()) {
                widget->waveformWidget->setPeaks(std::move(peaks));
                widget->waveformWidget->setPlayheadSec(-1.0);
            } else {
                // 失败：保留之前的 demo 波形，右下角提示"解码失败，显示占位波形"
                widget->waveformWidget->setPlaceholderText(QCoreApplication::translate("Nodes::AudioDecoderDataModel", "波形解码失败，显示占位波形"));
            }
        }


    private:
        /**
         * 函数级注释：开始异步解码波形（先查缓存，命中直接同步返回；未命中在线程池 decodeSync + 写缓存）
         * 期间用占位波形显示"生成波形中 xx%"进度文本
         */
        void startPeakDecodingForPath(const QString& absoluteFilePath)
        {
            if (!m_peakWatcher) return;
            const QFileInfo fi(absoluteFilePath);
            if (!fi.exists()) {
                widget->waveformWidget->setPlaceholderText(QStringLiteral("File not found"));
                return;
            }
            // 1. 缓存命中：直接同步 setPeaks，不走异步
            std::shared_ptr<AudioWaveformPeaks> cached;
            if (AudioPeakDecoder::loadFromCache(absoluteFilePath, cached) && cached && cached->isValid()) {
                widget->waveformWidget->setPeaks(std::move(cached));
                widget->waveformWidget->setPlayheadSec(-1.0);
                m_peakDecodingPath.clear();
                return;
            }
            // 2. 取消之前的解码（如存在），启动新解码
            if (m_peakWatcher->isRunning()) {
                // QtConcurrent::run 的 future 默认不支持 cancel，我们只靠 ABA 检查在 finished 时丢弃
            }
            widget->waveformWidget->setPlaceholderText(QStringLiteral("Generating waveform…"));
            m_peakDecodingPath = absoluteFilePath;

            QFuture<std::shared_ptr<AudioWaveformPeaks>> future = QtConcurrent::run(
                [absoluteFilePath]() -> std::shared_ptr<AudioWaveformPeaks> {
                    AudioPeakDecoder dec;
                    QString err;
                    auto p = dec.decodeSync(absoluteFilePath, &err);
                    if (p && p->isValid()) {
                        AudioPeakDecoder::saveToCache(absoluteFilePath, *p);
                    }
                    Q_UNUSED(err);
                    return p;
                });
            m_peakWatcher->setFuture(future);
        }

        /**
         * 函数级注释：切换到空文件/析构前，取消等待中的 watcher（取消不会真正中断后台线程，仅防止 finished 写入 UI）
         */
        void abortPeakDecoding()
        {
            m_peakDecodingPath.clear(); // ABA：后续 finished 回调会因 path != current 自动丢弃
            // 这里不调用 future.waitForFinished()，避免 UI 阻塞
        }

        /**
         * 函数级注释：根据 FFmpeg 初始化返回的时长/采样率生成假波形占位
         * 目的：音频选择后立即可见波形（真正的解码 peaks 生成留待后续迭代）
         */
        void rebuildDemoWaveformFromJson(QJsonObject* res) {
            if (!res || !widget || !widget->waveformWidget) return;
            const QVariantMap vmap = res->toVariantMap();
            bool okDur = false;
            double totalSec = 0.0;
            QVariant vDur = vmap.value("duration");
            if (vDur.isValid()) totalSec = vDur.toDouble(&okDur);
            if (!okDur || totalSec <= 0.0) totalSec = 0.0;
            bool okSr = false;
            int sampleRate = 48000;
            QVariant vSr = vmap.value("sample_rate");
            if (vSr.isValid()) {
                const int s = vSr.toInt(&okSr);
                if (okSr && s > 0) sampleRate = s;
            }
            int bins = 8192;
            if (totalSec > 0.0) {
                bins = std::max(1024, static_cast<int>(
                                    (totalSec * static_cast<double>(sampleRate)) / static_cast<double>(AudioWaveformPeaks::kSamplesPerBin) + 0.5));
            }
            widget->waveformWidget->setDurationSec(totalSec);
            widget->waveformWidget->setDemoData(bins, sampleRate);
        }

        AudioDecoderInterface *widget=new AudioDecoderInterface();
        //    界面控件
        std::shared_ptr<AudioDecoder> player=std::make_shared<AudioDecoder>();
        QString m_filePath="";
        bool m_loop=false;
        double m_volume = 0.0;
        bool m_playing = false;
        double m_progress = 0.0;
        bool isReady= false;
        bool m_suppressPlaySideEffects = false;

        // 波形解码异步对象与当前路径（用于 ABA 检查）
        QScopedPointer<QFutureWatcher<std::shared_ptr<AudioWaveformPeaks>>> m_peakWatcher;
        QString m_peakDecodingPath;

        // ---- 节点间同步（SyncData 体系）----
        std::shared_ptr<SyncSharedState> m_syncPublisher;  ///< 主机：发布本节点播放头
        std::shared_ptr<SyncSharedState> m_syncSource;     ///< 从机：待/已 attach 的源句柄（resolve 落空重试基准）
        QTimer* m_syncRetryTimer = nullptr;                ///< resolve 落空重试拍（源首写建通道后收敛即停）
        std::unique_ptr<NodeDataTypes::syncv2::SyncFollowerAdapter> m_follower;  ///< 【v2 Clocked 伺服从机】决策在基类
        bool m_syncCmdGuard = false;   ///< v2 命令路径触发本地走带时置位（防 Play 自挂起）
        /// 最近引擎位缓存（reportFollowerPosition 统一维护，GUI 线程私有）：
        /// applySyncCorrection 无操作守卫取用（引擎已在目标 1 帧内→跳过 seek）
        double m_lastSyncPos = 0.0;
        bool m_hasSyncPos = false;     ///< m_lastSyncPos 有效性（收到首个引擎位后置位）

    };
}
