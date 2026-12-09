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
#include "Common/BaseClass/AbstractDelegateModel.h"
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
            OutPortCount = 3;  // 0/1 = 声道输出，2 = SYNC 同步发布
            CaptionVisible = true;
            Caption = "Audio Decoder";
            WidgetEmbeddable = false;
            Resizable = true;
            PortEditable = true;

            // 主机侧：创建发布状态并交给解码器（播放线程每切片写入播放头）
            m_syncPublisher = std::make_shared<SyncSharedState>(QStringLiteral("AudioDecoder"));
            player->setSyncPublisher(m_syncPublisher);

            // 从机侧：轮询同步源的播放态，联动本节点启停（位置跟随在解码线程内）
            m_syncWatcher = new QTimer(this);
            m_syncWatcher->setInterval(40);   // 25Hz：显式停止沿最坏 40ms 内响应
            connect(m_syncWatcher, &QTimer::timeout, this, &AudioDecoderDataModel::onSyncWatchTick);
            m_syncWatcher->start();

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
                        widget->waveformWidget->setPlaceholderText(QCoreApplication::translate("Nodes::AudioDecoderDataModel", "音频初始化失败"));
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
                    widget->waveformWidget->setPlaceholderText(QCoreApplication::translate("Nodes::AudioDecoderDataModel", "请先选择音频文件"));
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
                        ? QCoreApplication::translate("Nodes::AudioDecoderDataModel", "暂停")
                        : QCoreApplication::translate("Nodes::AudioDecoderDataModel", "播放"));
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
            // 播放自然结束：强制复位按钮/进度（不依赖 setPlayingProperty 的 early-return）
            connect(player.get(), &AudioDecoder::playbackFinished,
                    this, [this]() {
                m_playing = false;
                m_progress = 0.0;
                {
                    QSignalBlocker blocker(widget->playButton);
                    widget->playButton->setAutoExclusive(false);
                    widget->playButton->setChecked(false);
                    widget->playButton->setText(QCoreApplication::translate("Nodes::AudioDecoderDataModel", "播放"));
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
            // 沿事件退订先于成员析构（订阅闭包持 QPointer 兜底，此处卫生退订）
            if (m_syncSource && m_syncEdgeListenerId) {
                m_syncSource->removeEdgeListener(m_syncEdgeListenerId);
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
                return (portIndex == 2) ? SyncData().type() : AudioData().type();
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
            // SYNC 发布端口：输出共享同步状态句柄（主机角色）
            if (port == 2) {
                return std::make_shared<SyncData>(m_syncPublisher);
            }

            // 创建新的AudioData并设置共享环形缓冲区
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
                    return (portIndex == 2) ? QStringLiteral("SYNC")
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
                    // SYNC 输入：绑定从机跟随源（断开时清空；重置跟随守卫防旧源基线误判）
                    auto sd = std::dynamic_pointer_cast<SyncData>(data);
                    auto* newSource = sd ? sd->getSharedState().get() : nullptr;
                    // 拔线（协议 v3）：原地定格零 seek——仅跟随态在播先停机
                    // （pausePlayback 无参=定格本地最后回调位置，播放头不动=
                    // 构造性零跳变；A' 拉齐退役）；本地接管态（m_syncFollowing=
                    // false，源停后用户手动走带中）拔线不打断（拽停/拽位均
                    // 违背协议「本地接管态落回本地时钟」）。**先停机后清源**。
                    if (!newSource && m_syncSource && m_playing && m_syncFollowing) {
                        pausePlayback();
                    }
                    // 沿事件订阅随源句柄切换（退订旧源→订阅新源；write 线程
                    // 回调只排队，QPointer 守卫接收者，GUI 线程落地 onSyncEdgeEvent）
                    if (m_syncSource && m_syncEdgeListenerId) {
                        m_syncSource->removeEdgeListener(m_syncEdgeListenerId);
                    }
                    m_syncEdgeListenerId = 0;
                    if (sd) {
                        m_syncSource = sd->getSharedState();
                    } else {
                        m_syncSource.reset();
                    }
                    if (m_syncSource) {
                        QPointer<AudioDecoderDataModel> guard(this);
                        m_syncEdgeListenerId = m_syncSource->addEdgeListener(
                            [guard](const NodeDataTypes::SyncEdgeEvent& ev) {
                                if (!guard) return;   // 节点已亡（分发悬垂兜底）
                                QMetaObject::invokeMethod(guard, [guard, ev]() {
                                    guard->onSyncEdgeEvent(ev);
                                }, Qt::QueuedConnection);
                            });
                    }
                    m_syncFollowing = false;
                    m_syncGuard.reset();
                    player->setSyncSource(m_syncSource);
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
            values["autoPlay"] = m_playing;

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
            } else if (values.contains(QStringLiteral("autoPlay"))) {
                shouldPlay = values[QStringLiteral("autoPlay")].toBool();
            }
            autoPlay = shouldPlay;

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
                    widget->waveformWidget->setPlaceholderText(QCoreApplication::translate("Nodes::AudioDecoderDataModel", "音频初始化失败"));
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
         * 函数级注释：从机启停联动——轮询同步源播放态
         * 源开始播放且本节点未播 → 自动起播（位置由解码线程跟随纠偏）；
         * 源停止且本节点在播 → 自动停止。位置跟随本身在解码线程内完成。
         */
    public slots:
        /**
         * 函数级注释：从机启停联动——按 SyncData 协议语义 v1 轮询同步源
         * 走 SyncFollowGuard 沿转译：
         * - 失联（version 静默 >150ms / active=false）→ 跟随中立即停机；
         * - 显式停止沿（playing true→false）→ 立即停机（复位 0 为本节点既有 UX）；
         * - 播放沿（false→true / 失联恢复 / 首见连接即播放）→ 恢复即同步：
         *   起播前定位到源位置（源位置超出本媒体时长时定格待命，回退沿基准
         *   每拍重试，源位置回到范围内后自动恢复跟随）；
         * - 稳态：接管象限——源态与本地态不一致 = 本地用户意志优先（不拽不拖）。
         * 位置跟随本身在解码线程 pollSyncTarget 内完成（含死区纠偏）。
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
                // 原地定格（v3：A' 拉齐退役——定格读数=本地最后回调位置，
                // 播放头不动=零跳变；断流多走量 ≤静默窗 160ms 为协议声明误差）
                if (m_syncFollowing && m_playing) {
                    pausePlayback();
                }
                m_syncFollowing = false;
                return;
            case SyncFollowGuard::Event::StopEdge:
                // 显式停止沿（轮询兜底）：原地定格（v3 语义，与事件路径幂等）
                pausePlayback();
                m_syncFollowing = false;
                return;
            case SyncFollowGuard::Event::StartEdge: {
                const double expected = m_syncSource->expectedNowSec();
                const double dur = player->durationSec();
                if (dur > 0.0 && expected >= dur - 0.05) {
                    // 源位置超出本媒体时长：不起播，定格在末尾待命（非跟随态）
                    m_syncGuard.rewindLastPlaying();
                    m_syncFollowing = false;
                    return;
                }
                // 起播=定格点直接续播（v3/方案3）：本地暂停点与源位差
                // ≤沿发现延迟（事件推送下≈0，轮询兜底 ≤40ms）时不 seek
                // 直接起播，恢复零跳变；仅偏差超采样窗（首挂起播/源跳位
                // 重定位）才显式重定位到裸源位置（A' 前向锚+40ms 退役——
                // 起播前跳 ≤40ms 的抖动源）
                const double current = (dur > 0.0) ? m_progress * dur : 0.0;
                if (std::fabs(expected - current)
                        > double(kSyncSampleBudgetMs) / 1000.0) {
                    player->seekTo(expected);
                }
                setPlayingProperty(true);
                m_syncFollowing = true;   // 源播放沿=无条件重新接管
                return;
            }
            case SyncFollowGuard::Event::None:
            default:
                break;
            }
        }

        /**
         * 函数级注释：【协议 v3】沿事件落地（write 线程 QueuedConnection 排队
         * 至此，GUI 线程）——沿主路，onSyncWatchTick 降级为兜底：
         * - 起播沿：EOF 待命守卫 → 带内直接起播（定格续播，零 seek 零跳变）；
         * - 停止沿：原地定格（pausePlayback 无参，零锚运算）；
         * 双通道去重：沿基准 m_syncGuard.lastPlaying 与轮询共享——事件先到
         * =权威沿（处理后翻转基准，轮询同沿自动去重）；轮询先到=事件到时
         * 基准已翻转，幂等跳过。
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
                const double dur = player->durationSec();
                if (dur > 0.0 && ev.positionSec >= dur - 0.05) {
                    // 源位置超出本媒体时长：沿被拒，回退沿基准（轮询每拍
                    // 重试），定格待命
                    m_syncGuard.lastPlaying = false;
                    m_syncFollowing = false;
                    return;
                }
                const double current = (dur > 0.0) ? m_progress * dur : 0.0;
                if (std::fabs(ev.positionSec - current)
                        > double(kSyncSampleBudgetMs) / 1000.0) {
                    player->seekTo(ev.positionSec);   // 首挂/源跳位重定位
                }
                setPlayingProperty(true);
                m_syncFollowing = true;
            } else {
                pausePlayback();   // 原地定格零 seek（v3）
                m_syncFollowing = false;
            }
        }

        /**
         * 函数级注释：接收解码器播放进度，同步到波形播放头与 progress 属性
         *  1. progress 属性：按 0.005% 粒度变化判断是否 emit，降低下游压力
         *  2. 波形播放头/右下角时间文本：无条件调用 setPlayheadSec(currentSec)，
         *     由 Widget 内部判断"播放头像素位置或时间文本是否变化"再决定是否重绘，
         *     解决"文字刷新不及时"(旧实现被 progress 百分位阈值挡住)
         */
        void onPlaybackProgress(double currentSec, double totalSec) {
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
            qDebug() << "循环播放:" << (checked ? "启用" : "禁用");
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
         * sync 停止沿/失联/拔线停机走此路径（v3 原地定格，不跳回 0 不拉齐）。
         * suppress 闸门复用：playingChanged 只做按钮回弹与属性/OSC 同步，
         * 跳过 lambda 里的二次 stop/start（那会走归零路径）。
         */
        void pausePlayback(bool alignToSource = false)
        {
            if (!m_playing) {
                return;
            }
            double pos;
            if (alignToSource && m_syncSource) {
                // 拉齐路径保留给显式重定位场合（v3 沿路径不再使用——
                // 原地定格=定格本地最后回调位置，零锚运算零跳变）
                pos = m_syncSource->expectedNowSec()
                      + double(kSyncSampleBudgetMs) / 1000.0;
                if (player->durationSec() > 0.0) {
                    pos = qMin(pos, player->durationSec());
                }
                player->stopPlay(/*resetPosition=*/false);
                player->seekTo(pos);   // 未播放态：起点记到定位处
            } else {
                // v3 轻量定格（2026-12-09）：锁内置停+记账，µs 级返回，
                // 不 wait 不 flush 不回卷——沿事件串行链不再被线程收尾
                // 阻塞（消除多从机定格互差的 GUI 队列排队项 80-120ms）。
                // m_progress 为最后回调值（误差<一个回调周期），缓冲内
                // 音频自然放完静音；stopPlayLight 内部已定格发布
                const double total = player->durationSec();
                pos = (total > 0.0) ? m_progress * total : 0.0;
                player->stopPlayLight(pos);
            }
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
                widget->waveformWidget->setPlaceholderText(QCoreApplication::translate("Nodes::AudioDecoderDataModel", "文件不存在"));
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
            widget->waveformWidget->setPlaceholderText(QCoreApplication::translate("Nodes::AudioDecoderDataModel", "正在生成波形…"));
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
        bool autoPlay=false;
        bool isReady= false;
        bool m_suppressPlaySideEffects = false;

        // 波形解码异步对象与当前路径（用于 ABA 检查）
        QScopedPointer<QFutureWatcher<std::shared_ptr<AudioWaveformPeaks>>> m_peakWatcher;
        QString m_peakDecodingPath;

        // ---- 节点间同步（SyncData 体系）----
        std::shared_ptr<SyncSharedState> m_syncPublisher;  ///< 主机：发布本节点播放头
        std::shared_ptr<SyncSharedState> m_syncSource;     ///< 从机：外部同步源句柄
        QTimer* m_syncWatcher = nullptr;                   ///< 源播放态轮询（v3 降级为兜底）
        quint64 m_syncEdgeListenerId = 0;                  ///< 【v3】沿事件订阅 id（0=未订阅）
        SyncFollowGuard m_syncGuard;                       ///< 协议语义 v1 沿转译/失联守卫（仅 GUI 线程访问）
        QElapsedTimer m_syncWatchClock;                    ///< 心跳静默计时基线（单调毫秒）
        bool m_syncFollowing = false;                      ///< 源跟随态（沿权威翻转）：true=位置口径来自源；false=本地接管自主

    };
}
