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
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/SyncData.h"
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

            // 从机侧：轮询同步源播放态，联动本节点启停（位置跟随在解码线程内）
            m_syncWatcher = new QTimer(this);
            m_syncWatcher->setInterval(kSyncSampleBudgetMs); // 25Hz：采样窗义务统一（协议头误差预算）
            connect(m_syncWatcher, &QTimer::timeout, this, &VideoDecoderDataModel::onSyncWatchTick);
            m_syncWatcher->start();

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
            // 沿事件退订先于成员析构（订阅闭包持 QPointer 兜底，此处卫生退订）
            if (m_syncSource && m_syncEdgeListenerId) {
                m_syncSource->removeEdgeListener(m_syncEdgeListenerId);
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
            // SYNC 输入：绑定从机跟随源（断开时清空，停止跟随）
            if (portIndex == 4) {
                auto sd = std::dynamic_pointer_cast<SyncData>(data);
                auto* newSource = sd ? sd->getSharedState().get() : nullptr;
                // 拔线（协议 v3）：原地定格零 seek——仅跟随态在播先停机
                // （syncFreezeAtSource v3 语义=定格最后解码帧不 seek；A' 拉齐
                // 退役）；本地接管态（m_syncFollowing=false，源停后用户手动
                // 走带中）拔线不打断（拽停/拽位均违背协议「本地接管态落回
                // 本地时钟」）。**先停机后清源**。
                if (!newSource && m_syncSource && isPlaying && m_syncFollowing) {
                    syncFreezeAtSource();
                }
                // 沿事件订阅随源句柄切换（退订旧源→订阅新源；write 线程回调
                // 只排队，QPointer 守卫接收者，GUI 线程落地 onSyncEdgeEvent）
                if (m_syncSource && m_syncEdgeListenerId) {
                    m_syncSource->removeEdgeListener(m_syncEdgeListenerId);
                }
                m_syncEdgeListenerId = 0;
                m_syncSource = sd ? sd->getSharedState() : nullptr;
                if (m_syncSource) {
                    QPointer<VideoDecoderDataModel> guard(this);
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
                player->setSyncSource(m_syncSource);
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
                ? QCoreApplication::translate("Nodes::VideoDecoderInterface", "暂停")
                : QCoreApplication::translate("Nodes::VideoDecoderInterface", "播放"));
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
         * 函数级注释：sync 停机沿统一定格入口（v3 原地定格，A' 拉齐退役）
         * 停止/失联/拔线定格在最后解码帧（停机不解码刷新，帧级差异静止
         * 无感），内部起点停在当前位——播放头不动=构造性零跳变，跨端定格
         * 互差=各端跟随残差（±半帧物理下限）。恢复沿走带内续播（事件
         * 推送下与定格点差≈0），首挂/源跳位才显式重定位。
         * 仅跟随态拔线同走本函数（**先停机后清源**顺序）；本地接管态拔线
         * 不打断（与 Lost 门控同语义）。
         */
        void syncFreezeAtSource() {
            if (!isReady || !m_syncSource) {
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
         * @brief 从机启停联动——按 SyncData 协议 v3 轮询同步源（沿事件
         * 主路的轮询兜底）走 SyncFollowGuard 沿转译：
         * - 失联（version 静默 >160ms / active=false）→ 跟随中立即停机；
         * - 显式停止沿（playing true→false）→ 原地定格零 seek（与事件路径幂等）；
         * - 播放沿（false→true / 失联恢复 / 首见连接即播放）→ 恢复即同步：
         *   带内定格点直接起播（零 seek 零跳变；源位置超出本媒体时长时定格
         *   待命，回退沿基准每拍重试，源位置回到范围内后自动恢复跟随）；
         * - 稳态：接管象限——源态与本地态不一致 = 本地用户意志优先（不拽不拖）。
         * 位置跟随本身在解码线程内完成（含死区纠偏）。
         */
        void onSyncWatchTick() {
            // 网格相位校正（先于采样处理）：把下次触发对齐到墙钟 40ms 公共
            // 网格——多从机同拍发现停止/失联，定格点互差 <5ms（协议头误差预算）
            m_syncWatcher->setInterval(static_cast<int>(syncGridNextDelayMs(
                kSyncSampleBudgetMs, QDateTime::currentMSecsSinceEpoch())));
            if (!m_syncSource) {
                return;
            }
            if (!m_syncWatchClock.isValid()) {
                m_syncWatchClock.start();
            }
            const SyncState snap = m_syncSource->read();
            // 协议 v3：沿主路=沿事件推送（onSyncEdgeEvent），本 tick 降级为
            // 兜底（沿基准 m_syncGuard.lastPlaying 共享 → 事件先到则同沿去重）
            switch (m_syncGuard.feed(snap, m_syncWatchClock.elapsed())) {
            case SyncFollowGuard::Event::Lost:
                // 失联：仅跟随态停机（本地接管态=用户手动走带，不打断）；
                // 原地定格（v3：A' 拉齐退役；断流多走量 ≤静默窗 160ms 为
                // 协议声明误差）
                if (m_syncFollowing && isPlaying) {
                    syncFreezeAtSource();
                }
                m_syncFollowing = false;
                return;
            case SyncFollowGuard::Event::StopEdge:
                // 显式停止沿（轮询兜底）：原地定格（v3 语义，与事件路径幂等）
                syncFreezeAtSource();
                m_syncFollowing = false;
                return;
            case SyncFollowGuard::Event::StartEdge: {
                const double expected = m_syncSource->expectedNowSec();
                const double dur = player->getDurationSec();
                if (dur > 0.0 && expected >= dur - 0.05) {
                    // 源位置超出本媒体时长：不起播，定格在末尾待命（非跟随态）
                    m_syncGuard.rewindLastPlaying();
                    m_syncFollowing = false;
                    return;
                }
                // 起播=定格点直接续播（v3/方案3）：本地定格点与源位差 ≤沿
                // 发现延迟（事件推送下≈0，轮询兜底 ≤40ms）时不 seek 直接
                // 起播，恢复零跳变；仅偏差超采样窗（首挂起播/源跳位重定位）
                // 才显式 seekTo 裸源位置（A' 前向锚+40ms 退役——起播前跳
                // ≤40ms 抖动源）
                if (std::fabs(expected - m_currentSec)
                        > double(kSyncSampleBudgetMs) / 1000.0) {
                    player->seekTo(expected);
                }
                setPlay(true);
                m_syncFollowing = true;   // 源播放沿=无条件重新接管
                return;
            }
            case SyncFollowGuard::Event::None:
            default:
                break;
            }
        }

        /**
         * @brief 【协议 v3】沿事件落地（write 线程 QueuedConnection 排队至此，
         * GUI 线程）——沿主路，onSyncWatchTick 降级为兜底：
         * - 起播沿：EOF 待命守卫 → 带内直接起播（定格续播，零 seek 零跳变）；
         * - 停止沿：原地定格（syncFreezeAtSource v3 语义，零 seek）；
         * 双通道去重：沿基准 m_syncGuard.lastPlaying 与轮询共享。
         */
        void onSyncEdgeEvent(NodeDataTypes::SyncEdgeEvent ev) {
            if (!m_syncSource) {
                return;   // 事件在途期间源被拔：沿由拔线分支处理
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
                const double dur = player->getDurationSec();
                if (dur > 0.0 && ev.positionSec >= dur - 0.05) {
                    // 源位置超出本媒体时长：沿被拒，回退沿基准（轮询每拍
                    // 重试），定格待命
                    m_syncGuard.lastPlaying = false;
                    m_syncFollowing = false;
                    return;
                }
                if (std::fabs(ev.positionSec - m_currentSec)
                        > double(kSyncSampleBudgetMs) / 1000.0) {
                    player->seekTo(ev.positionSec);   // 首挂/源跳位重定位
                }
                setPlay(true);
                m_syncFollowing = true;
            } else {
                syncFreezeAtSource();   // 原地定格零 seek（v3）
                m_syncFollowing = false;
            }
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
        std::shared_ptr<SyncSharedState> m_syncSource;     ///< 从机：外部同步源句柄
        QTimer* m_syncWatcher = nullptr;                   ///< 源播放态轮询（v3 降级为兜底）
        quint64 m_syncEdgeListenerId = 0;                  ///< 【v3】沿事件订阅 id（0=未订阅）
        SyncFollowGuard m_syncGuard;                       ///< 协议 v3 沿转译/失联守卫（仅 GUI 线程访问）
        QElapsedTimer m_syncWatchClock;                    ///< 心跳静默计时基线（单调毫秒）
        bool m_syncFollowing = false;                      ///< 源跟随态（沿权威翻转）：true=位置口径来自源；false=本地接管自主

    };
}
