#pragma once
#include "QtNodes/NodeDelegateModel"
#include <QtCore/QObject>
#include <iostream>
#include <QPushButton>
#include "NodeDataList.hpp"
#include "VideoDecoderInterface.hpp"
#include "QFileDialog"
#include <memory>

#include "QtNodes/Definitions"

#include "QTimer"
#include <QElapsedTimer>
#include <QPointer>
#include "VideoDecoder.hpp"
#include "QThread"
#include "Common/AppConfig/ConfigManager.h"
#include "Common/AppConfig/ConstantDefines.h"
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/SyncData.h"
#include "Common/DataTypes/Sync/SyncFollowerAdapter.h"
#include "Common/DataTypes/Sync/SyncChannelRegistry.h"
#include "Common/Devices/TimestampGenerator/TimestampGenerator.hpp"
#include <cmath>
#include "StatusContainer/GlobalEventBus.hpp"
#include "Common/DataTypes/ImageGpuUpload.h"

using namespace std;
using QtNodes::NodeData;
using QtNodes::NodeDataType;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using QtNodes::NodeId;
using QtNodes::NodeRole;

using namespace NodeDataTypes;

namespace Nodes
{
    /**
     * @file VideoDecoderDataModel.hpp
     * @brief QtNodes 视频解码节点模型：UI + 端口 + 与 VideoDecoder 引擎桥接
     *
     * ## 端口
     *
     * | 方向 | 索引 | 类型        | 说明                          |
     * |------|------|-------------|-------------------------------|
     * | In   | 0    | Variable    | PLAY/STOP（bool）             |
     * | In   | 1    | Variable    | STOP（bool，true 则停止）     |
     * | In   | 2    | Variable    | LOOP                          |
     * | In   | 3    | Variable    | GAIN（dB）                    |
     * | In   | 4    | Sync        | SYNC 跟随源（从机角色）       |
     * | Out  | 0    | ImageData   | 视频帧（共享 Image ring buffer）|
     * | Out  | 1..N | AudioData   | 各声道（共享 Audio ring buffer）|
     * | Out  | N+1  | Sync        | SYNC 发布（主机角色，播放头） |
     *
     * ## 视频数据流（与 ImageLoader / Capture 一致）
     *
     * ```
     * VideoDecoder (videoLoop)
     *       → processVideoFrame / uploadPendingVideoFrame (GUI)
     *       → ImageTimestampRingQueue::pushFrame
     * m_outImageData ──共享句柄──→ 下游 WindowDisplay / ImageShow
     *       下游按 TimestampGenerator tick 调用 getLatestFrame()，无需 dataUpdated
     * ```
     *
     * ## 音频数据流
     *
     * VideoDecoder::getAudioBuffer(ch) 提供各声道 AudioTimestampRingQueue；
     * outData(port>0) 每次返回绑定对应 buffer 的 AudioData 共享句柄。
     *
     * ## OSC / 属性绑定
     *
     * ExternalBinding 将 fileName / loop / volume / play 暴露给 GlobalEventBus 与属性树。
     */
    class VideoDecoderDataModel : public AbstractDelegateModel
    {
    Q_OBJECT
    Q_PROPERTY(QString fileName READ getFileName WRITE setFileName NOTIFY fileNameChanged)
    Q_PROPERTY(bool loop READ getLoop WRITE setLoop NOTIFY loopChanged)
    Q_PROPERTY(double volume READ getVolume WRITE setVolume NOTIFY volumeChanged)
    Q_PROPERTY(bool play READ getPlay WRITE setPlay NOTIFY playChanged)
    Q_PROPERTY(double position READ getPosition WRITE setPosition NOTIFY positionChanged)

    public:
        /**
         * @brief 构造节点：UI 绑定、ring buffer 初始化、GL 预热、信号连接
         *
         * - ensureImageDataBuffer：创建 m_outImageData + m_outputBuffer（默认 8 槽）
         * - setVideoImageBuffer：注入 VideoDecoder，供解码后 push 纹理帧
         * - ImageGpuUpload::warmup()：在 GUI 线程预创建 QOffscreenSurface，避免解码首帧报错
         * - playbackProgress / playbackFinished 使用 QueuedConnection 更新 UI
         */
        VideoDecoderDataModel(){
            InPortCount = 5;   ///< 0=PLAY 1=STOP 2=LOOP 3=GAIN 4=SYNC（从机跟随源）
            OutPortCount = 4;  ///< 初始 1 视频 + 2 音频 + 1 SYNC（与媒体库拖拽模板一致）；loadVideoFile 后按实际声道数调整
            CaptionVisible = true;
            Caption = "Video Decoder";
            WidgetEmbeddable = false;
            Resizable = false;
            PortEditable = true;

            // ── 属性 ↔ UI 控件 OSC 绑定 ──
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "fileName";
                b.control=widget->fileSelectComboBox;
                AbstractDelegateModel::registerExternalBinding("/fileName", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "loop";
                b.control=widget->loopCheckBox;
                AbstractDelegateModel::registerExternalBinding("/loop", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "volume";
                b.control=widget->volumeSlider;
                AbstractDelegateModel::registerExternalBinding("/volume", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "play";
                b.control=widget->playButton;
                AbstractDelegateModel::registerExternalBinding("/play", this, b);
            }

            // ── SYNC 双角色 ──
            // 主机侧：创建发布状态并交给解码器（播放线程每视频帧/音频切片写入播放头）
            m_syncPublisher = std::make_shared<SyncSharedState>(QStringLiteral("VideoDecoder"));
            player->setSyncPublisher(m_syncPublisher);

            // 从机侧：【v2 Clocked 伺服从机】订阅外部同步源通道，决策（命令去重/
            // 失联守卫/伺服律）全在 SyncFollowerBase，本节点只装配四命令动作；
            // 位置纠偏不再在解码线程内联（v1 pollSyncTarget*/expectedNowSec 退役）。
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
                    // 【latencySec 申报】从机自身输出延迟：解码帧以
                    // timestamp = ++lastTimestamp_ + FIXED_DELAY_FRAMES 节拍
                    // 推进（VideoDecoder.cpp videoLoop；解码 pacing 等全局钟
                    // 追平才推下一帧）——可见位恒滞后引擎写入位一个
                    // FIXED_DELAY_FRAMES(5) 帧解码管线（25fps 下 200ms）。
                    dm.latencySec = double(AppConfigs::FIXED_DELAY_FRAMES) / fps;
                    return dm;
                });

            // 【v2 resolve 落空重试拍】源 v1 快照未 write 过时 SyncAutoBridge 尚未
            // 建通道（通道只在 write/setActive/析构咽喉点 ensure）——连线事件拍
            // resolve 落空不能锁死：本 timer 40ms 重试，源首写后收敛即停。
            m_syncRetryTimer = new QTimer(this);
            m_syncRetryTimer->setInterval(40);
            connect(m_syncRetryTimer, &QTimer::timeout,
                    this, &VideoDecoderDataModel::retrySyncAttach);

            // ── UI 事件 → 模型属性 ──
            connect(widget->fileSelectComboBox, &SelectorComboBox::textChanged, this, &VideoDecoderDataModel::setFileName);
            connect(widget->playButton, &QPushButton::clicked, this, &VideoDecoderDataModel::setPlay);
            connect(widget->volumeSlider, &FloatDragValueWidget::valueChanged, this, &VideoDecoderDataModel::setVolume);
            connect(widget->loopCheckBox, &QCheckBox::toggled, this, &VideoDecoderDataModel::setLoop);

            // 进度条拖动定位：松手时按比例 seek（拖动过程只更新显示，避免 seek 风暴）
            connect(widget->progressSlider, &QSlider::sliderReleased, this, [this]() {
                if (m_totalSec > 0.0) {
                    setPosition(widget->progressSlider->value() / 1000.0 * m_totalSec);
                }
            });

            // ── 视频输出：共享 Image ring buffer ──
            ensureImageDataBuffer(m_outImageData, m_outputBuffer);
            player->setVideoImageBuffer(m_outputBuffer);
            ImageGpuUpload::instance().warmup();

            // ── 解码引擎 → UI 反馈（跨线程，Queued）──
            connect(player, &VideoDecoder::playbackProgress, this, &VideoDecoderDataModel::onPlaybackProgress, Qt::QueuedConnection);
            // 【v2 伺服新鲜位挂点】videoLoop 每帧/音频每切片（40ms 级）广播
            // 引擎实时位——committed 上报专用主通道。此前唯一通道是 0.1s 节流
            // 的 playbackProgress：committed 每 100ms 才步进，err=源连续外推−
            // committed 呈锯齿，约半数时间超 2 帧(80ms) Seek 阈值 → Seek 每
            // 200ms 全量 flush = 节奏性顿挫（2026-12-12 实测回归，根因=598f5fd8
            // 迁移把伺服基准挂在了 UI 节流通道上）。新鲜位上报后 committed
            // 滞后 ≤1 帧，err 恒落 Slew/保持带（引擎无微步原语=自然静默）。
            connect(player, &VideoDecoder::enginePositionChanged,
                    this, &VideoDecoderDataModel::onSyncEnginePosition, Qt::QueuedConnection);
            // 播放到尾=停止归零（下次播放从头；与 TimeLine/Audio/Curve 到尾语义一致）
            connect(player, &VideoDecoder::playbackFinished, this, [this]() {
                stopAndReset();
            }, Qt::QueuedConnection);

            connect(widget->stopButton, &QPushButton::clicked, this, &VideoDecoderDataModel::stopAndReset);

            widget->volumeSlider->setValue(-10.0);
            m_volume = -10.0;
        }

        /** @brief 停止播放并等待 VideoDecoder 线程退出 */
        ~VideoDecoderDataModel(){
            // v2 从机退订先于成员析构（通道连接先于 follower 释放）；重试拍先停
            if (m_syncRetryTimer) {
                m_syncRetryTimer->stop();
            }
            if (m_follower) {
                m_follower->detach();
            }
            if (player->getPlaying()){
                player->stopPlay();
            }
        }
        
        QString getFileName() const { return m_fileName; }

        /** @brief 设置媒体库相对路径并触发 loadVideoFile */
        void setFileName(const QString& fileName) {
            if (m_fileName == fileName) return;
            m_fileName = fileName;
            {
                QSignalBlocker blocker(widget->fileSelectComboBox);
                widget->fileSelectComboBox->setText(m_fileName);
            }
            loadVideoFile(m_fileName);
            
            emit fileNameChanged(m_fileName);
        }

        bool getLoop() const { return m_loop; }
        void setLoop(bool loop) {
            if (m_loop == loop) return;
            m_loop = loop;
            
            QSignalBlocker blocker(widget->loopCheckBox);
            widget->loopCheckBox->setChecked(m_loop);
            
            player->setLooping(m_loop);
            
            emit loopChanged(m_loop);
        }

        double getVolume() const { return m_volume; }
        void setVolume(double volume) {
            if (qFuzzyCompare(m_volume, volume)) return;
            m_volume = volume;
            
            QSignalBlocker blocker(widget->volumeSlider);
            widget->volumeSlider->setValue(m_volume);
            
            player->setVolume(m_volume);
            
            emit volumeChanged(m_volume);
        }
        
        /** @brief 订阅 GlobalEventBus，支持 OSC 远程控制 file / loop / volume / play / position */
        void afterModelReady() override {
            GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/fileName"), this, SLOT(onGlobalEvent(GlobalEvent)));
            GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/loop"), this, SLOT(onGlobalEvent(GlobalEvent)));
            GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/volume"), this, SLOT(onGlobalEvent(GlobalEvent)));
            GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/play"), this, SLOT(onGlobalEvent(GlobalEvent)));
            GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/stop"), this, SLOT(onGlobalEvent(GlobalEvent)));
            GlobalEventBus::instance()->subscribe(AbstractDelegateModel::makeFullOscAddress("/position"), this, SLOT(onGlobalEvent(GlobalEvent)));
        }

        NodeDataType dataType(PortType portType, PortIndex portIndex) const override
        {
            switch (portType) {
            case PortType::In:
                return (portIndex == 4) ? SyncData().type() : VariableData().type();
            case PortType::Out:
                    if (portIndex == 0)
                        return ImageData().type();
                    if (portIndex + 1 >= OutPortCount)
                        return SyncData().type();   // 末端口 = SYNC 发布
                    return AudioData().type();
                default:
                    return VariableData().type();
            }

            return VariableData().type();
        }

        /**
         * @brief 返回各输出端口的共享数据句柄
         *
         * - port 0：稳定的 m_outImageData（内含 m_outputBuffer 共享指针）
         * - port ≥1：AudioData，绑定 player->getAudioBuffer(port - 1)
         *
         * 连接建立时调用；下游持有同一 shared_ptr，实时读 ring buffer 最新帧。
         */
        std::shared_ptr<NodeData> outData(PortIndex port) override
        {
            if (port == 0) {
                return m_outImageData;
            }

            // SYNC 发布端口（末端口）：输出共享同步状态句柄（主机角色）
            if (port + 1 >= OutPortCount) {
                return std::make_shared<SyncData>(m_syncPublisher);
            }

            auto audioData = std::make_shared<AudioData>();
            audioData->setSharedAudioBuffer(player->getAudioBuffer(port - 1));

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
                    return "PLAY/STOP";
                case 1:
                    return "STOP";
                case 2:
                    return "LOOP";
                case 3:
                    return "GAIN";
                case 4:
                    return "SYNC";
                default:
                    return "";
                }
            case PortType::Out:
                    if (portIndex == 0) return "Image";
                    if (portIndex + 1 >= OutPortCount) return "SYNC";
                    return "CH "+QString::number(portIndex);
            default:
                return "";
            }


        }

        /** @brief 外部 Variable 端口驱动播放控制；In 4 为 SYNC 跟随源绑定 */
        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            // SYNC 输入：【v2 从机】连线即经 SyncChannelRegistry 解析 v2 通道
            //（源侧桥已下沉至 DataTypes SyncSharedState::write 咽喉点自动转写
            // SyncAutoBridge）；从机按源实例地址（指针键控）resolve。
            // 断线（data == nullptr）detach——跟随中在播先原地定格零 seek（先停
            // 后清源），本地接管态不打断。
            if (portIndex == 4) {
                auto sd = (data != nullptr) ? std::dynamic_pointer_cast<SyncData>(data) : nullptr;
                auto v1Source = sd ? sd->getSharedState() : nullptr;
                if (!v1Source && m_follower && m_follower->isFollowing() && isPlaying) {
                    syncFreezeAtSource();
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

            auto d = std::dynamic_pointer_cast<VariableData>(data);
            if (d == nullptr) return;

            switch (portIndex) {
            case 0: 
                setPlay(d->asBool());
                break;
            case 1:
                if (d->asBool()) stopAndReset();   // 本地主动停止=归零回起点（TimeLine 同款）
                break;
            case 2:
                setLoop(d->asBool());
                break;
            case 3:
                setVolume(d->asNumber());
                break;
            }
        }

        QWidget *embeddedWidget() override
        {
            return widget;
        }

        QJsonObject save() const override
        {
            QJsonObject modelJson = NodeDelegateModel::save();
            modelJson["filePath"] = m_fileName;
            modelJson["isLoop"] = m_loop;
            modelJson["volume"] = m_volume;
            modelJson["play"] = isPlaying;
            modelJson["autoPlay"] = isPlaying;
            return modelJson;
        }

        void load(const QJsonObject &p) override
        {
            const QJsonObject modelJson = p;

            bool shouldPlay = false;
            if (modelJson.contains(QStringLiteral("play"))) {
                shouldPlay = modelJson[QStringLiteral("play")].toBool();
            } else if (modelJson.contains(QStringLiteral("autoPlay"))) {
                shouldPlay = modelJson[QStringLiteral("autoPlay")].toBool();
            }
            autoPlay = shouldPlay;

            if (modelJson.contains(QStringLiteral("isLoop"))) {
                setLoop(modelJson[QStringLiteral("isLoop")].toBool());
            }

            if (modelJson.contains(QStringLiteral("volume"))) {
                setVolume(modelJson[QStringLiteral("volume")].toDouble());
            }

            const QString savedFile = modelJson.value(QStringLiteral("filePath")).toString();
            if (!savedFile.isEmpty() && savedFile != m_fileName) {
                isPlaying = false;
                setFileName(savedFile);
            } else if (!savedFile.isEmpty() && !isReady) {
                isPlaying = false;
                m_fileName = savedFile;
                {
                    QSignalBlocker blocker(widget->fileSelectComboBox);
                    widget->fileSelectComboBox->setText(m_fileName);
                }
                loadVideoFile(m_fileName);
            }

            const auto applyPlayState = [this, shouldPlay]() {
                if (shouldPlay && isReady) {
                    setPlay(true);
                } else {
                    setPlay(false);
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

        /** @brief 处理 OSC Command：/file /loop /volume /play */
        void onGlobalEvent(const GlobalEvent& ev) {
            if (ev.kind == GlobalEventKind::Command) {
                QString localPath = ev.address.mid(ev.address.lastIndexOf("/") + 1);
                if (localPath == "file") setFileName(ev.payload.toString());
                else if (localPath == "loop") setLoop(ev.payload.toBool());
                else if (localPath == "volume") setVolume(ev.payload.toDouble());
                else if (localPath == "play") setPlay(ev.payload.toBool());   // false=暂停定格
                else if (localPath == "stop") stopAndReset();   // /stop=停止归零（与 TimeLine onStopPlay 一致）
                else if (localPath == "position") setPosition(ev.payload.toDouble());

            }
        }

        /**
         * @brief 加载媒体库文件并初始化解码器
         *
         * 1. 拼接绝对路径 MEDIA_LIBRARY_STORAGE_DIR + fileName
         * 2. 清空 m_outputBuffer（换源时不保留旧帧）
         * 3. initializeFFmpeg → 动态增删音频输出端口（1 视频 + N 声道）
         * 4. 若换源前正在播放则 resumePlay
         */
        void loadVideoFile(QString fileName)
        {
            if(fileName != "")
            {
                filePath = AppConstants::MEDIA_LIBRARY_STORAGE_DIR + "/" + fileName;
                const bool resumePlay = isPlaying || player->getPlaying();

                ensureImageDataBuffer(m_outImageData, m_outputBuffer);
                player->setVideoImageBuffer(m_outputBuffer);
                if (m_outputBuffer) {
                    m_outputBuffer->clear();
                }

                auto res = player->initializeFFmpeg(filePath);

                if(!res){
                    isReady = false;
                    isPlaying = false;
                    emit playChanged(false);
                    return;
                }
                delete res;

                // 按实际声道数调整 Out 端口：port0=视频，port1..N=各声道，末端口=SYNC
                unsigned int channels = player->getChannels();
                unsigned int newOutPortCount = 1 + channels + 1; // 视频 + 声道 + SYNC 发布

                if (newOutPortCount != OutPortCount) {
                    if (newOutPortCount > OutPortCount) {
                        emit portsAboutToBeInserted(PortType::Out, OutPortCount, newOutPortCount - OutPortCount);
                        OutPortCount = newOutPortCount;
                        emit portsInserted();
                    } else {
                        emit portsAboutToBeDeleted(PortType::Out, newOutPortCount, OutPortCount - newOutPortCount);
                        OutPortCount = newOutPortCount;
                        emit portsDeleted();
                    }
                }

                isReady = true;

                if (resumePlay) {
                    setPlay(true);
                }
            }
        }

        /**
         * @brief 开始/停止播放
         *
         * toPlay=true：stopPlay 后 startPlay，从 m_startPositionSec（上次定格/
         * 定位点）起播；false：**暂停**——定格当前位置（stopPlay 后 seekTo 记
         * 回恢复起点，走带三分语义 2026-12-09 与 TimeLine/Curve 对齐；sync 停
         * 止沿/失联/拔线停机也走此路径=定格不跳回）。归零用 stopAndReset()。
         * 未 loadVideoFile 成功（!isReady）时忽略播放请求。
         */
        void setPlay(bool toPlay) {

            if (!isReady) {
                isPlaying = false;
                emit playChanged(false);
                syncPlayButton();
                return;
            }
            // 【v2 接管语义】本地走带入口（PLAY 端口/按钮/OSC /play）：用户意志
            // 优先——本地起播脱离跟随（源 Play 沿白名单自动重跟），本地暂停按
            // 源态分派（sync 命令路径经 m_syncCmdGuard 守卫抑制）
            syncTakeoverOnLocalTransport(toPlay);
            if (!toPlay) {
                // 暂停：定格当前位置（先取位置再停线程；seekTo 未播放态把
                // m_startPositionSec 记到定格处，startPlay 从此续播）
                const double pos = player->getPositionSec();
                player->stopPlay();
                player->seekTo(pos);
                isPlaying=false;
                emit playChanged(false);
            }else {
                player->stopPlay();
                player->startPlay();
                isPlaying=true;
                emit playChanged(true);
            }
            syncPlayButton();

        }
        /** 停止并归零（走带三分语义）：推进停 + 恢复起点清零，下次播放从头
         *  （STOP 输入口/OSC /stop/播放到尾用；与 TimeLine onStopPlay 一致）。 */
        void stopAndReset() {
            if (!isReady) {
                isPlaying = false;
                emit playChanged(false);
                syncPlayButton();
                return;
            }
            // 【v2 接管语义】本地停止（归零）：源播放中脱离跟随，源暂停中回归
            // 对齐（自然 EOF 路径同经此处——跟随中 EOF 即定格待命等源回拉）
            syncTakeoverOnLocalTransport(false);
            player->stopPlay();
            player->seekTo(0.0);   // 未播放态：起点归零（下次播放从头）
            isPlaying = false;
            emit playChanged(false);
            syncPlayButton();
        }
        /** @brief 播放按钮状态/文字回弹（checkable + 播放/暂停文字切换）。 */
        void syncPlayButton() {
            if (widget->playButton->isChecked()!=isPlaying) {
                widget->playButton->blockSignals(true);
                widget->playButton->setChecked(isPlaying);
                widget->playButton->blockSignals(false);
            }
            widget->playButton->setText(isPlaying
                ? QStringLiteral("Pause")
                : QStringLiteral("Play"));
        }
        bool getPlay() {
            return isPlaying;
        }

        /** @brief 当前播放头（秒）；来自解码引擎最近已知位置 */
        double getPosition() const {
            return player->getPositionSec();
        }

        /**
         * @brief 定位播放头（秒）
         * OSC /position、属性树、进度条拖动共用入口；播放中经 pendingSeek 通道
         * 由解码线程执行（音/视频双路同目标 seek），未播放时直接定位文件。
         */
        void setPosition(double sec) {
            player->seekTo(sec);
            emit positionChanged(sec);
        }

        /** @brief 更新进度条与时间标签（由 playbackProgress 信号驱动） */
        void onPlaybackProgress(double currentSec, double totalSec) {
            // 【v2 Clocked 挂点】引擎积分位上报：committed 三位一体推进（面板
            // 读数=恢复起播点=伺服基准）。跟随中倒退拒报（防回跳守卫断言）；
            // 接管态（!following）任意方向合法。
            reportFollowerPosition(currentSec);
            m_currentSec = currentSec;
            m_totalSec = totalSec;
            if (totalSec > 0) {
                int value = static_cast<int>((currentSec / totalSec) * 1000);
                widget->progressSlider->blockSignals(true);
                widget->progressSlider->setValue(value);
                widget->progressSlider->blockSignals(false);
            }

            QString currentTimeStr = formatTime(currentSec);
            QString totalTimeStr = formatTime(totalSec);
            widget->timeLabel->setText(currentTimeStr + " / " + totalTimeStr);
        }

        /**
         * 【v2 Clocked 挂点】引擎位上报统一步骤：跟随中倒退拒报（防回跳守卫
         * 断言，伺服期收敛靠源位逼近不回拉）；接管态（!following）任意方向
         * 合法。同时缓存最近引擎位（GUI 线程私有）供 applySyncCorrection
         * 无操作守卫取用。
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
         * 【v2 伺服新鲜位主通道】enginePositionChanged（每帧/每切片，无节流）：
         * committed 新鲜度主通道；0.1s 节流的 playbackProgress 只余 UI 职责
         * ——曾因 committed 锯齿超 2 帧 Seek 阈值导致 Seek 每 200ms 全量
         * flush 的节奏性顿挫（2026-12-12 回归修复）。
         */
        void onSyncEnginePosition(double sec) {
            reportFollowerPosition(sec);
        }

        /**
         * 函数级注释：sync 停机沿统一定格入口（v3 原地定格，A' 拉齐退役）
         * 停止/失联/拔线定格在最后解码帧（停机不解码刷新，帧级差异静止
         * 无感），内部起点停在当前位——播放头不动=构造性零跳变，跨端定格
         * 互差=各端跟随残差（±半帧物理下限）。恢复沿走带内续播（事件
         * 推送下与定格点差≈0），首挂/源跳位才显式重定位。
         * 仅跟随态拔线同走本函数（**先停机后清源**顺序）；本地接管态拔线
         * 不打断（与 Lost 门控同语义）。
         */
        void syncFreezeAtSource() {
            if (!isReady) {
                setPlay(false);
                return;
            }
            // v3 原地定格（轻量版，2026-12-09）：锁内置停+记账，µs 级返回，
            // 不 join 不 flush 不回卷——沿事件串行链不再被线程收尾阻塞
            // （消除多从机定格互差的 GUI 队列排队项 80-120ms）。线程在
            // 当前迭代末自行退出（≤1帧），画面定格在已上传的最后解码帧，
            // 内部起点记到最后播放头——播放头不动=构造性零跳变，恢复沿
            // 带内续播（stopPlayLight 内部已定格发布，级联沿不受影响）
            player->stopPlayLight();
            isPlaying = false;
            emit playChanged(false);
            syncPlayButton();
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
         *   源 Play 沿经白名单自动重新跟随；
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
         * - applySyncStop：stopPlayLight 原地定格（µs 级，不归零）+ 冻结位与
         *   命令权威位差 >1 帧才显式 seekTo 对齐（防御）。
         * - applySyncLocate：seekTo 忠实跳（唯一无 Play 的位置突变来源）。
         * - applySyncCorrection：Video 按 owner 裁决 Seek-only——逐帧伺服无
         *   Slew（无变速）无 Step（丢/补帧会闪帧）；Slew/Step 降级「等下拍」
         *   不动作，仅 Seek 档（|err|>2 帧=80ms，基类限频 ≥200ms）硬拉。
         * 面板读数 = 解码播放头（onPlaybackProgress → reportEnginePosition
         * 回报基类 committed，三位一体）。
         */
        NodeDataTypes::syncv2::expected<void, NodeDataTypes::syncv2::Refusal>
        applySyncPlay(const NodeDataTypes::syncv2::SyncCommand& cmd) {
            if (!isReady) {
                return NodeDataTypes::syncv2::unexpected(
                    NodeDataTypes::syncv2::Refusal::EngineBusy);
            }
            const double dur = player->getDurationSec();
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
                player->seekTo(cmd.positionSec);
            }
            setPlay(true);   // 定格点续播：零定位零跳变
            m_syncCmdGuard = false;
            return {};
        }

        /** Stop：定格不归零（复用 syncFreezeAtSource 本体）；>1 帧防御性对齐 */
        void applySyncStop(const NodeDataTypes::syncv2::SyncCommand& cmd) {
            m_syncCmdGuard = true;
            syncFreezeAtSource();
            m_syncCmdGuard = false;
            // 差 ≤1 帧（40ms）只认本地冻结位（Stop 权威位与本地冻结位本应
            // ≤1 帧，此为防御对齐）
            if (std::fabs(cmd.positionSec - player->getPositionSec()) > 0.04) {
                player->seekTo(cmd.positionSec);
            }
        }

        /** Locate：忠实跳到新位（唯一无 Play 的位置突变来源） */
        void applySyncLocate(const NodeDataTypes::syncv2::SyncCommand& cmd) {
            player->seekTo(cmd.positionSec);
            Q_EMIT positionChanged(cmd.positionSec);
        }

        /**
         * 纠偏动作（决策在基类伺服律）：Seek-only 裁决——Slew/Step 降级
         * 「等下拍」（不动作），仅 Seek 硬拉（基类已限频 ≥200ms）。
         */
        void applySyncCorrection(double errSec, NodeDataTypes::syncv2::SyncFollowerBase::Correct how) {
            if (!m_follower || how != NodeDataTypes::syncv2::SyncFollowerBase::Correct::Seek) {
                return;   // Slew/Step 降级：等下拍（Seek-only）
            }
            // 【无操作守卫（镜像主 Timeline TimelineSyncFollower，2026-12-12
            // 顿挫回归修复）】引擎已在目标 1 帧内 = 只是 committed 陈旧（UI
            // 进度 0.1s 节流队列滞后），跳过防重复 flush（每次 seekTo=双解码
            // 环路 seek+flush+重锚=可听顿挫/闪帧）。
            auto* gen = TimestampGenerator::getInstance();
            const double fps = (gen && gen->getFrameRate() > 0.0)
                ? double(gen->getFrameRate()) : 25.0;
            const double targetSec = m_follower->committedSec() + errSec;
            if (m_hasSyncPos
                && std::fabs(targetSec - m_lastSyncPos) <= 1.0 / fps) {
                return;
            }
            player->seekTo(m_follower->committedSec() + errSec);
        }

    signals:
        void fileNameChanged(QString fileName);
        void loopChanged(bool loop);
        void volumeChanged(double volume);
        void playChanged(bool playing);
        void positionChanged(double position);

    private:
        QString formatTime(double seconds) {
            int m = static_cast<int>(seconds) / 60;
            int s = static_cast<int>(seconds) % 60;
            return QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
        }

        /** 输出端口 0：ImageData 共享句柄，指向 m_outputBuffer */
        std::shared_ptr<NodeDataTypes::ImageData> m_outImageData;
        /** 视频帧 GPU 纹理 ring buffer，由 VideoDecoder 在 GUI 线程 push */
        std::shared_ptr<NodeDataTypes::ImageTimestampRingQueue> m_outputBuffer;

        VideoDecoderInterface *widget=new VideoDecoderInterface();  ///< 文件选择 / 播放 / 进度 UI
        VideoDecoder *player=new VideoDecoder();                    ///< 解码引擎

        QString filePath="";      ///< 媒体库绝对路径（MEDIA_LIBRARY_STORAGE_DIR + fileName）
        QString m_fileName="";    ///< 媒体库相对文件名（save/load 用）
        bool m_loop=false;
        double m_volume = -10.0;
        bool autoPlay=false;      ///< load 后是否自动播放
        bool isReady= false;      ///< initializeFFmpeg 是否成功
        bool isPlaying= false;    ///< 与 UI playButton 同步的播放状态
        double m_currentSec = 0.0; ///< 最近进度（秒）
        double m_totalSec = 0.0;   ///< 媒体总时长（进度条 seek 换算用）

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
