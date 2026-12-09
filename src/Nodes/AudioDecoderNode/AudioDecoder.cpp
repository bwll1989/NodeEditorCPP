#pragma once
#include <QDebug>
#include <cmath>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <QtCore/QObject>
#include "QJsonObject"
#include "Common/DataTypes/AudioData.h"  // 确保包含此头文件
#include "AudioDecoder.hpp"
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
}
#include <iostream>
#include <cmath>
#include <QObject>
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <portaudio.h>
#include <QDateTime>
#include "TimestampGenerator/AudioThreadRealtime.hpp"
#include "Common/AppConfig/ConstantDefines.h"
// #include <Common/Devices/AudioPipe/AudioPipe.h>
static const int SAMPLE_RATE = 48000;

/**
 * @brief 根据当前全局时间戳帧率获取每帧采样数
 * @return 每帧采样数
 */
static int samplesPerChannelForTimestampFrame()
{
    return TimestampGenerator::getInstance()->getSamplesPerFrame(SAMPLE_RATE);
}
// 在构造函数中添加新的成员变量初始化
AudioDecoder::AudioDecoder(QObject *parent)
    : QThread(parent)
    , formatContext(nullptr)
    , codecContext(nullptr)
    , codec(nullptr)
    , audioFrame(nullptr)
    , packet(nullptr)
    , swrContext(nullptr)
    , resampledBuffer(nullptr)
    , audioStreamIndex(-1)
    , isPlaying(false)
    , isLooping(false)
    , volume(0.5f)
    , timestampGenerator_(TimestampGenerator::getInstance())  // 获取全局时间戳生成器实例
    , m_durationSec(0.0)
    , m_startPositionSec(0.0)
    , m_pendingSeekSec(-1.0)
{
    qRegisterMetaType<AudioFrame>("AudioFrame");
    connect(this, &AudioDecoder::audioFrameReady,
            this, &AudioDecoder::handleAudioFrame,
            Qt::DirectConnection);
}

AudioDecoder::~AudioDecoder() {
    stopPlay();
    cleanupFFmpeg();
}

QJsonObject* AudioDecoder::initializeFFmpeg(const QString &filePath){
    // 切换曲目 / 重复初始化前先释放旧上下文，避免泄漏与悬空指针
    cleanupFFmpeg();
    formatContext = nullptr;
    codecContext = nullptr;
    codec = nullptr;
    swrContext = nullptr;
    audioStreamIndex = -1;
    m_durationSec = 0.0;
    avformat_network_init();
    if (avformat_open_input(&formatContext, filePath.toStdString().c_str(), nullptr, nullptr) != 0) {
        qDebug()<<"打开文件失败"<<filePath.toStdString().c_str();
        return nullptr;
    }
    //打开文件，并读取格式信息到格式上下文formatContext

    if (avformat_find_stream_info(formatContext, nullptr) != 0) {
        qDebug()<<"找不到流信息";
        return nullptr;
    }
    
    audioStreamIndex = av_find_best_stream(formatContext, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audioStreamIndex==-1) {
        return nullptr;
    }

    codec = avcodec_find_decoder(formatContext->streams[audioStreamIndex]->codecpar->codec_id);//获取codec

    if (!codec) {
        // 找不到解码器
        return nullptr;
    }
    //查找解码器

    codecContext= avcodec_alloc_context3(codec);
    int ret=avcodec_parameters_to_context(codecContext, formatContext->streams[audioStreamIndex]->codecpar);
    if (ret< 0) {
        qDebug()<<"解码器参数设置失败";
        // 解码器参数设置失败
        return nullptr;
    }
    if (avcodec_open2(codecContext, codec, nullptr) < 0) {
        qDebug()<<"打开解码器失败";
        return nullptr;
    }

    // 检查是否需要重采样
    bool needsResampling = (codecContext->sample_rate != SAMPLE_RATE) ||
                          (codecContext->sample_fmt != AV_SAMPLE_FMT_FLT);

    // // 只有在需要重采样时才初始化重采样器
    if (needsResampling) {
        // 在initializeFFmpeg中改进通道布局设置
        AVChannelLayout outChannelLayout;
        AVChannelLayout inChannelLayout = codecContext->ch_layout;

        // 保持原始通道数，避免不必要的通道转换
        if (inChannelLayout.nb_channels == 1) {
            outChannelLayout = AV_CHANNEL_LAYOUT_MONO;
        } else if (inChannelLayout.nb_channels == 2) {
            outChannelLayout = AV_CHANNEL_LAYOUT_STEREO;
        } else {
            // 对于多声道音频，保持原始布局
            outChannelLayout = inChannelLayout;
        }

        // 在initializeFFmpeg中改进重采样器配置
        if (swr_alloc_set_opts2(&swrContext,
                                &outChannelLayout,
                                AV_SAMPLE_FMT_FLT,
                                SAMPLE_RATE, // 输出采样率
                                &inChannelLayout,
                                codecContext->sample_fmt,
                                codecContext->sample_rate,
                                0,
                                nullptr)!= 0)
        {
            qDebug()<<"swr_alloc_set_opts2 fail";
            return nullptr;
        }

        // 针对不同采样率优化重采样质量参数
        if (codecContext->sample_rate == 44100) {
            // 44100Hz到48000Hz的特殊优化
            av_opt_set(swrContext, "resampler", "swr", 0);
            av_opt_set_int(swrContext, "filter_size", 64, 0);  // 更大的滤波器
            av_opt_set_int(swrContext, "phase_shift", 12, 0);  // 更高的相位偏移
            av_opt_set_double(swrContext, "cutoff", 0.99, 0);  // 更高的截止频率
            av_opt_set(swrContext, "dither_method", "shibata", 0); // 更好的抖动方法
            av_opt_set_int(swrContext, "linear_interp", 1, 0);
            av_opt_set_int(swrContext, "exact_rational", 1, 0);
        } else {
            // 通用重采样参数
            av_opt_set(swrContext, "resampler", "swr", 0);
            av_opt_set_int(swrContext, "filter_size", 32, 0);
            av_opt_set_int(swrContext, "phase_shift", 10, 0);
            av_opt_set_double(swrContext, "cutoff", 0.98, 0);
            av_opt_set(swrContext, "dither_method", "triangular", 0);
            av_opt_set_int(swrContext, "linear_interp", 1, 0);
            av_opt_set_int(swrContext, "exact_rational", 1, 0);
        }

        ret=swr_init(swrContext);
        if(ret<0)
        {
            qDebug()<<"swrContext fail"<<ret;
            return nullptr;
        }
    }

    auto *res= new QJsonObject();
    res->insert("path",filePath);
    res->insert("bit_rate",QString::number(codecContext->bit_rate));
    res->insert("sample_fmt",codecContext->sample_fmt);
    res->insert("channels",QString::number(codecContext->ch_layout.nb_channels));
    res->insert("sample_rate",QString::number(codecContext->sample_rate));
    res->insert("codec",codec->name);
    res->insert("frame_rate",codec->name);
    // 精确时长（秒）：优先使用 AVStream.duration / AVStream.time_base，避免 duration_estimation 可能的空值
    double totalSec = 0.0;
    AVStream* st = formatContext->streams[audioStreamIndex];
    if (st != nullptr && st->duration != AV_NOPTS_VALUE && st->time_base.num > 0 && st->time_base.den > 0) {
        totalSec = static_cast<double>(st->duration) * static_cast<double>(st->time_base.num) / static_cast<double>(st->time_base.den);
    }
    if (totalSec <= 0.0 && formatContext->duration != AV_NOPTS_VALUE) {
        // 回退：容器级 duration（AV_TIME_BASE = 1e-6）
        totalSec = static_cast<double>(formatContext->duration) / static_cast<double>(AV_TIME_BASE);
    }
    if (totalSec < 0.0) totalSec = 0.0;
    res->insert("duration", totalSec);
    m_durationSec = totalSec;
    m_startPositionSec = 0.0;
    m_pendingSeekSec = -1.0;
    return res;
}

bool AudioDecoder::seekFileToSec(double sec)
{
    if (!formatContext || audioStreamIndex < 0) {
        return false;
    }
    if (sec < 0.0) {
        sec = 0.0;
    }
    if (m_durationSec > 0.0 && sec > m_durationSec) {
        sec = m_durationSec;
    }

    AVStream* st = formatContext->streams[audioStreamIndex];
    int64_t timestamp = 0;
    if (st && st->time_base.num > 0 && st->time_base.den > 0) {
        timestamp = static_cast<int64_t>(sec / av_q2d(st->time_base) + 0.5);
    } else {
        timestamp = static_cast<int64_t>(sec * AV_TIME_BASE);
    }

    const int seekRet = av_seek_frame(formatContext, audioStreamIndex, timestamp, AVSEEK_FLAG_BACKWARD);
    if (seekRet < 0) {
        // 回退：按时间戳全局 seek
        const int64_t tsGlobal = static_cast<int64_t>(sec * AV_TIME_BASE);
        av_seek_frame(formatContext, -1, tsGlobal, AVSEEK_FLAG_BACKWARD);
    }

    if (codecContext) {
        avcodec_flush_buffers(codecContext);
    }

    if (swrContext) {
        uint8_t* flushBuffer = nullptr;
        const int samplesPerChannel = samplesPerChannelForTimestampFrame();
        const int flushSize = samplesPerChannel * 2 * 4;
        flushBuffer = static_cast<uint8_t*>(av_malloc(flushSize));
        if (flushBuffer) {
            swr_convert(swrContext, &flushBuffer, samplesPerChannel, nullptr, 0);
            av_freep(&flushBuffer);
            swr_init(swrContext);
        }
    }

    pendingInterleavedPcm_.clear();
    pendingSamplesPerChannel_ = 0;
    lastChannels_ = 0;
    return true;
}

void AudioDecoder::clearPcmAndChannelBuffers()
{
    for (auto& pair : channelAudioBuffers) {
        if (pair.second) {
            pair.second->setActive(false);
            pair.second->clear();
            pair.second->setActive(true);
        }
    }
    pendingInterleavedPcm_.clear();
    pendingSamplesPerChannel_ = 0;
    lastChannels_ = 0;
}

void AudioDecoder::seekTo(double sec)
{
    // 轻量停止后的快速重定位防护：线程退出中（isRunning 但未播放）先在
    // 锁外等它退出，避免下方 seekFileToSec 与存活线程的 av_read_frame
    // 竞态；播放中（走 pendingSeek 通道）或线程已退净时跳过，拖拽不受影响
    bool threadStopping = false;
    {
        QMutexLocker probe(&mutex);
        threadStopping = !isPlaying && isRunning();
    }
    if (threadStopping) {
        wait(3000);   // 锁外等待退出中的线程（通常<1帧，3s 仅极端兜底）
    }

    QMutexLocker locker(&mutex);
    if (sec < 0.0) {
        sec = 0.0;
    }
    if (m_durationSec > 0.0 && sec > m_durationSec) {
        sec = m_durationSec;
    }
    m_startPositionSec = sec;
    if (isPlaying) {
        // 播放中：交给解码线程尽快执行，避免在主线程 seek 与解码竞态
        m_pendingSeekSec = sec;
        m_pendingAnchorRecalib = true;
    } else if (formatContext) {
        seekFileToSec(sec);
    }
}

double AudioDecoder::startPositionSec() const
{
    return m_startPositionSec;
}

double AudioDecoder::durationSec() const
{
    return m_durationSec;
}

bool AudioDecoder::hasSyncSource()
{
    QMutexLocker locker(&syncPtrMutex_);
    return syncSource_ != nullptr;
}

void AudioDecoder::startPlay(){
    // 轻量停止后的快速恢复防护：线程若仍在退出中，先等它退出（通常<1帧，
    // 上限 3s 仅极端兜底）——避免下方锁内 seekFileToSec 与存活线程的
    // av_read_frame 竞态；线程已退出时 wait 立即返回
    if (isRunning()) {
        wait(3000);
    }

    QMutexLocker locker(&mutex);

    // 定位到当前起始位置（支持拖拽后从中间开始播）
    if (formatContext) {
        seekFileToSec(m_startPositionSec);
        m_pendingSeekSec = -1.0;
    }

    isPlaying = true;
    start();  // 启动线程开始播放
}

/**
 * @brief 停止音频播放
 * 确保线程安全地停止播放并清理所有缓冲区
 * @param resetPosition 是否将解码起点复位到 0
 */
void AudioDecoder::stopPlay(bool resetPosition) {
    bool wasPlaying = false;
    {
        QMutexLocker locker(&mutex);
        wasPlaying = isPlaying;
        isPlaying = false;
        m_pendingSeekSec = -1.0;
        if (resetPosition) {
            m_startPositionSec = 0.0;
        }
        condition.wakeAll();
    }

    // 等待线程结束（在锁外进行）；EOF 路径下线程可能仍在收尾
    if (wasPlaying && isRunning()) {
        wait(3000); // 等待最多3秒
    } else if (!wasPlaying && isRunning()) {
        // 播放线程已把 isPlaying 置 false 并正在 emit finished：再等一下收尾
        wait(3000);
    }

    // 线程停止后再清理缓冲区
    {
        QMutexLocker locker(&mutex);
        clearPcmAndChannelBuffers();

        if (swrContext) {
            uint8_t* flushBuffer = nullptr;
            int flushSize = 2048 * 2 * 4;
            flushBuffer = (uint8_t*)av_malloc(flushSize);
            if (flushBuffer) {
                swr_convert(swrContext, &flushBuffer, 2048, nullptr, 0);
                av_freep(&flushBuffer);
            }
        }

        if (formatContext) {
            seekFileToSec(resetPosition ? 0.0 : m_startPositionSec);
        }
        if (resetPosition) {
            m_startPositionSec = 0.0;
        }
        m_pendingSeekSec = -1.0;
    }

    // 定格发布（锁外）：位置=最后切片处，playing=false
    publishSyncState(false);
}

/**
 * @brief 轻量停止（协议 v3 沿路径专用）：锁内置停+定格记账，µs 级返回
 *
 * 沿事件在 GUI 线程串行落地，多从机的停止沿互差 = 各端定格动作耗时之和
 * 的排队效应——本接口把定格动作从「wait 线程 + swr flush + 回卷文件」
 * （毫秒级文件 IO）压缩为锁内几个写（µs 级），消除 GUI 队列里排在其后
 * 的轻量从机（TimeLine/Curve）被拖慢的 80-120ms。
 *
 * 音频定格：不 wait 不清缓冲——run 循环见 isPlaying=false 自行退出，
 * 缓冲内音频自然放完后静音（≤缓冲时长）；定格位置由调用方传入。
 */
void AudioDecoder::stopPlayLight(double freezeSec) {
    {
        QMutexLocker locker(&mutex);
        if (!isPlaying) {
            return;   // 已停（EOF 收尾/重复沿）：幂等无操作
        }
        isPlaying = false;
        m_pendingSeekSec = -1.0;
        if (freezeSec >= 0.0) {
            m_startPositionSec = freezeSec;   // 定格记账：恢复从此续播
        }
        condition.wakeAll();
    }

    // 定格发布（锁外）：publisher 端口非空时把 playing=false 写入共享
    // 状态——级联下游的停止沿依赖 write 的翻转检测，不可省略
    publishSyncState(false);
}

void AudioDecoder::setVolume(double vol) {
    QMutexLocker locker(&mutex);
    volume = vol;
}
    

float AudioDecoder::getVolume() const {
    return volume;
}
    

void AudioDecoder::setLooping(bool loop) {
    QMutexLocker locker(&mutex);
    isLooping = loop;
}


bool AudioDecoder::getLooping() const {
    return isLooping;
}


bool AudioDecoder::getPlaying() const
{
    return isPlaying;
}

void AudioDecoder::setSyncSource(std::shared_ptr<NodeDataTypes::SyncSharedState> src)
{
    QMutexLocker locker(&syncPtrMutex_);
    syncSource_ = std::move(src);
}

void AudioDecoder::setSyncPublisher(std::shared_ptr<NodeDataTypes::SyncSharedState> pub)
{
    QMutexLocker locker(&syncPtrMutex_);
    syncPublisher_ = std::move(pub);
}

void AudioDecoder::setSyncDeadZoneSec(double sec)
{
    // 钳制到 [10ms, 500ms]，避免极端值导致纠偏失效或 seek 风暴
    syncDeadZoneSec_ = qBound(0.01, sec, 0.5);
}

/**
 * @brief 从机跟随：读取同步源快照，外推期望位置，超出死区时经 pendingSeek 纠偏
 * 在播放线程调用；复用 m_pendingSeekSec 通道（含清 PCM 缓冲），与用户拖拽 seek 共用执行路径
 */
void AudioDecoder::pollSyncTarget()
{
    std::shared_ptr<NodeDataTypes::SyncSharedState> src;
    {
        QMutexLocker locker(&syncPtrMutex_);
        src = syncSource_;
    }
    if (!src) {
        return;
    }
    const NodeDataTypes::SyncState snap = src->read();
    if (!snap.active || !snap.playing) {
        return; // 源暂停/失效：保持当前播放状态，由 DataModel 层做启停联动
    }

    const double chunkSec = double(samplesPerChannelForTimestampFrame()) / double(SAMPLE_RATE);
    const double targetSec = src->expectedNowSec(); // 源此刻期望位置（读取+按全局时钟外推）
    const double curSec = syncAnchorSec_
        + double(lastTimestamp_ - syncAnchorTick_) * chunkSec; // 本机播放头估计

    // 至少已发出一个切片再判，避免启动瞬间的锚点噪声
    if (lastTimestamp_ <= syncAnchorTick_) {
        return;
    }
    if (std::fabs(targetSec - curSec) > syncDeadZoneSec_) {
        QMutexLocker locker(&mutex);
        // 源位置已超出媒体末尾：不再反复 seek 到 duration（否则源每外推一步就空 seek 一次）；
        // 停止动作交给 DataModel 层 EOF 联动 / watcher 超时保护
        if (m_durationSec > 0.0 && targetSec >= m_durationSec - 0.05) {
            return;
        }
        double v = targetSec;
        if (v < 0.0) v = 0.0;
        if (m_durationSec > 0.0 && v > m_durationSec) v = m_durationSec;
        m_startPositionSec = v;
        m_pendingSeekSec = m_startPositionSec;
        // seek 执行后用实际解码出的 packet.pts 重锚，消除 BACKWARD 落点回退误差
        m_pendingAnchorRecalib = true;
    }
}

/**
 * @brief 主机发布：将当前播放头（锚点外推值）+ 全局帧计数写入共享状态
 * 在播放线程、每个固定切片（约40ms）发出后调用，心跳随切片节奏自然更新
 */
void AudioDecoder::publishSyncState(bool playing)
{
    std::shared_ptr<NodeDataTypes::SyncSharedState> pub;
    {
        QMutexLocker locker(&syncPtrMutex_);
        pub = syncPublisher_;
    }
    if (!pub) {
        return;
    }
    const double chunkSec = double(samplesPerChannelForTimestampFrame()) / double(SAMPLE_RATE);
    const double curSec = syncAnchorSec_ + double(lastTimestamp_ - syncAnchorTick_) * chunkSec;
    pub->write(curSec, lastTimestamp_, playing);
}
       

void AudioDecoder::handleAudioFrame(AudioFrame frame) {

    int bytesPerSample = frame.bitsPerSample / 8;
    int samplesPerChannel = frame.data.size() / (bytesPerSample * frame.channels);

    for (int channel = 0; channel < frame.channels; channel++) {
        if (!channelAudioBuffers[channel])
            channelAudioBuffers[channel] = std::make_shared<AudioTimestampRingQueue>();

        AudioFrame channelFrame;
        channelFrame.sampleRate = frame.sampleRate;
        channelFrame.channels = 1;
        channelFrame.bitsPerSample = frame.bitsPerSample;
        channelFrame.timestamp = frame.timestamp;

        QByteArray channelData;
        channelData.resize(samplesPerChannel * bytesPerSample);

        const float* inputData = reinterpret_cast<const float*>(frame.data.constData());
        float* outputData = reinterpret_cast<float*>(channelData.data());

        const float* src = inputData + channel;
        float* dst = outputData;

        // Optimization for interleaved to planar conversion
        int unrolledSamples = (samplesPerChannel / 8) * 8;
        for (int sample = 0; sample < unrolledSamples; sample += 8) {
            dst[0] = src[0];
            dst[1] = src[frame.channels];
            dst[2] = src[frame.channels * 2];
            dst[3] = src[frame.channels * 3];
            dst[4] = src[frame.channels * 4];
            dst[5] = src[frame.channels * 5];
            dst[6] = src[frame.channels * 6];
            dst[7] = src[frame.channels * 7];

            src += frame.channels * 8;
            dst += 8;
        }

        for (int sample = unrolledSamples; sample < samplesPerChannel; sample++) {
            outputData[sample] = inputData[sample * frame.channels + channel];
        }
        channelFrame.data = channelData;
        channelAudioBuffers[channel]->pushFrame(channelFrame);
    }
}


std::shared_ptr<AudioTimestampRingQueue> AudioDecoder::getAudioBuffer(int index)
{
    if (!channelAudioBuffers[index])
        channelAudioBuffers[index] = std::make_shared<AudioTimestampRingQueue>();
    return channelAudioBuffers[index];
}

void AudioDecoder::run()  {
    playAudio();
}


void AudioDecoder::playAudio() {
    // 解码生产线程纳入 MMCSS，降低 OS 忙时调度抖动
    AudioThreadRealtimeGuard realtimeGuard(L"Pro Audio");

    AVPacket packet;
    audioFrame = av_frame_alloc();
    uint8_t* outputBuffer = nullptr;
    int outputBufferSize = 0;
    lastTimestamp_=timestampGenerator_->getCurrentFrameCount();

    // 同步锚点初始化：启动位置 + 当前全局帧计数（后续随 seek/回卷更新）
    syncAnchorSec_ = m_startPositionSec;
    syncAnchorTick_ = lastTimestamp_;

    // 重置累积缓冲区，防止上次播放残留
    pendingInterleavedPcm_.clear();
    pendingSamplesPerChannel_ = 0;
    lastChannels_ = 0;

    // 获取原始音频参数
    int originalSampleRate = codecContext->sample_rate;
    int originalChannels = codecContext->ch_layout.nb_channels;

    // 检查是否需要重采样
    bool needsResampling = (originalSampleRate != SAMPLE_RATE) || (codecContext->sample_fmt != AV_SAMPLE_FMT_FLT);

    // 预缓冲控制变量
    int frameCount = 0;
    double lastEmitTime = -1.0;

    bool endedByEof = false;

    // 循环播放的主循环
    do {
        // 重置文件指针到开始位置（用于循环播放；无额外间隔，避免听感中断）
        // 从机模式禁用本地回绕：以同步源为准，EOF 按自然结束处理
        if (frameCount > 0 && isLooping && !hasSyncSource()) {
            double loopTotalSec = 0.0;
            {
                QMutexLocker locker(&mutex);
                seekFileToSec(0.0);
                m_startPositionSec = 0.0;
                // 同步锚点重置：回卷到 0
                syncAnchorSec_ = 0.0;
                syncAnchorTick_ = lastTimestamp_;
                lastEmitTime = -1.0;
                loopTotalSec = m_durationSec > 0.0 ? m_durationSec
                    : (formatContext && formatContext->duration != AV_NOPTS_VALUE
                           ? formatContext->duration / (double)AV_TIME_BASE : 0.0);
            }
            emit playbackProgress(0.0, loopTotalSec);
        }

        while (isPlaying) {
            // ---- 从机跟随：先检查同步源是否要求纠偏（写入 m_pendingSeekSec）----
            pollSyncTarget();

            // 处理拖拽 seek（播放中）
            double seekProgressSec = -1.0;
            double seekProgressTotal = 0.0;
            {
                QMutexLocker locker(&mutex);
                if (m_pendingSeekSec >= 0.0) {
                    const double seekSec = m_pendingSeekSec;
                    m_pendingSeekSec = -1.0;
                    seekFileToSec(seekSec);
                    lastEmitTime = -1.0;
                    clearPcmAndChannelBuffers();
                    // 同步锚点重置：从新位置继续外推
                    syncAnchorSec_ = seekSec;
                    syncAnchorTick_ = lastTimestamp_;
                    seekProgressSec = seekSec;
                    seekProgressTotal = m_durationSec > 0.0 ? m_durationSec
                        : (formatContext && formatContext->duration != AV_NOPTS_VALUE
                               ? formatContext->duration / (double)AV_TIME_BASE : 0.0);
                }
            }
            if (seekProgressSec >= 0.0) {
                emit playbackProgress(seekProgressSec, seekProgressTotal);
            }

            if (av_read_frame(formatContext, &packet) < 0) {
                break; // EOF 或读失败
            }

            // 发送播放进度信号
            if (packet.stream_index == audioStreamIndex) {
                 double currentSec = 0.0;
                 if (packet.pts != AV_NOPTS_VALUE) {
                     currentSec = packet.pts * av_q2d(formatContext->streams[packet.stream_index]->time_base);
                 }

                 // seek 落点校准：首个解码出的 packet 实际位置可能与 seekSec 有
                 // BACKWARD 关键帧回退差，用真实 pts 重锚同步外推基准
                 if (m_pendingAnchorRecalib && currentSec > 0.0) {
                     syncAnchorSec_ = currentSec;
                     syncAnchorTick_ = lastTimestamp_;
                     m_pendingAnchorRecalib = false;
                 }

                 double totalSec = m_durationSec;
                 if (totalSec <= 0.0 && formatContext->duration != AV_NOPTS_VALUE) {
                     totalSec = formatContext->duration / (double)AV_TIME_BASE;
                 }

                 // 限制发送频率，避免UI刷新过快 (例如每0.1秒刷新一次)
                 if (std::abs(currentSec - lastEmitTime) >= 0.1) {
                     emit playbackProgress(currentSec, totalSec);
                     lastEmitTime = currentSec;
                 }
            }

            if (packet.stream_index == audioStreamIndex) {
                if (avcodec_send_packet(codecContext, &packet) < 0) {
                    continue;
                }

                while (avcodec_receive_frame(codecContext, audioFrame) >= 0) {
                    // qDebug()<<audioFrame->nb_samples;
                    if (needsResampling && swrContext) {
                        // ==================== 重采样输出采样数计算 ====================

                        // 获取重采样器内部延迟的采样数（以原始采样率为单位）
                        int64_t delay = swr_get_delay(swrContext, originalSampleRate);

                        // 添加延迟合理性检查，避免异常延迟值
                        if (delay < 0 || delay > audioFrame->nb_samples * 4) {
                            delay = 0;  // 重置异常延迟
                            qDebug() << "Warning: Abnormal resampler delay detected, reset to 0";
                        }

                        // 计算重采样后的输出采样数
                        int64_t outputSamples = av_rescale_rnd(
                            delay + audioFrame->nb_samples,
                            SAMPLE_RATE,
                            originalSampleRate,
                            AV_ROUND_UP
                        );

                        // 更严格的安全检查：限制输出采样数为合理范围
                        int64_t maxOutputSamples = (audioFrame->nb_samples * SAMPLE_RATE / originalSampleRate) + 64;
                        if (outputSamples > maxOutputSamples) {
                            outputSamples = maxOutputSamples;
                            qDebug() << "Warning: Output samples clamped from" << outputSamples << "to" << maxOutputSamples;
                        }

                        // 确保最小输出采样数
                        if (outputSamples < audioFrame->nb_samples / 2) {
                            outputSamples = audioFrame->nb_samples;
                        }

                        // ==================== 输出缓冲区大小计算 ====================

                        int outputChannels = originalChannels;
                        int newSize = outputSamples * outputChannels * 4; // float is 4 bytes

                        // 动态调整输出缓冲区大小
                        if (outputBufferSize < newSize) {
                            av_freep(&outputBuffer);
                            outputBufferSize = newSize;
                            outputBuffer = (uint8_t*)av_mallocz(outputBufferSize);
                            if (!outputBuffer) {
                                qDebug() << "Failed to allocate output buffer";
                                break;
                            }
                        }

                        // 清零缓冲区
                        memset(outputBuffer, 0, newSize);

                        // ==================== 执行重采样转换 ====================

                        int samplesResampled = swr_convert(
                            swrContext,
                            &outputBuffer,
                            outputSamples,
                            (const uint8_t**)audioFrame->data,
                            audioFrame->nb_samples
                        );

                        if (samplesResampled < 0) {
                            qDebug() << "swr_convert failed:" << samplesResampled;
                            continue;
                        }

                        if (samplesResampled > 0) {
                            // 应用音量控制
                            applyVolume(outputBuffer, samplesResampled, outputChannels);
                            // 将数据切片为1920*channels并发送
                            frameCount += processPcmAndEmitFixedFrames(outputBuffer,
                                                                       samplesResampled,
                                                                       outputChannels,
                                                                       SAMPLE_RATE);
                        }
                    }
                    else {
                        // 不需要重采样的情况（48000Hz且已经是FLT格式）
                        if (codecContext->sample_fmt != AV_SAMPLE_FMT_FLT) {
                            qDebug() << "Warning: Expected FLT format but got" << codecContext->sample_fmt;
                            continue;
                        }
                        // 直接使用原始数据
                        applyVolume(audioFrame->data[0], audioFrame->nb_samples, originalChannels);
                        frameCount += processPcmAndEmitFixedFrames(audioFrame->data[0],
                                                                   audioFrame->nb_samples,
                                                                   originalChannels,
                                                                   SAMPLE_RATE);
                    }
                }
            }
            av_packet_unref(&packet);
        }

        if (isPlaying && (!isLooping || hasSyncSource())) {
            // 从机模式下禁用本地回绕：EOF 按"自然结束"处理，
            // 否则从机 + Loop 会卡死在 isPlaying=true 但解码线程已退出
            endedByEof = true;
        }
    } while (isPlaying && isLooping && !hasSyncSource()); // 循环播放条件

    if (endedByEof) {
        const double totalSec = m_durationSec > 0.0 ? m_durationSec
            : (formatContext && formatContext->duration != AV_NOPTS_VALUE
                   ? formatContext->duration / (double)AV_TIME_BASE : 0.0);
        // 先把进度推到末尾，再通知结束，便于 UI 一致复位
        emit playbackProgress(totalSec, totalSec);
        {
            QMutexLocker locker(&mutex);
            isPlaying = false;
            m_startPositionSec = 0.0;
            m_pendingSeekSec = -1.0;
        }
        // 定格发布：源侧播放结束（跟随端据此联动停止）
        publishSyncState(false);
        emit playbackFinished();
    }

    // 清理资源
    if (audioFrame) {
        av_frame_free(&audioFrame);
    }
    if (outputBuffer) {
        av_freep(&outputBuffer);
    }
}

void AudioDecoder::cleanupFFmpeg(){
    if (swrContext) {
        swr_free(&swrContext);
    }
    if (codecContext) {
        avcodec_free_context(&codecContext);
    }
    if (formatContext) {
        avformat_close_input(&formatContext);
    }
    if (audioFrame) {
        av_frame_free(&audioFrame);
    }
    if (packet) {
        av_packet_free(&packet);
    }
    if (resampledBuffer) {
        av_free(resampledBuffer);
        resampledBuffer = nullptr;
    }
    audioStreamIndex = -1;
}

/**
 * @brief 应用音量调整到音频数据（volume为分贝值）
 * @param data 音频数据指针
 * @param sampleCount 采样点数量
 * @param channels 声道数
 */
void AudioDecoder::applyVolume(uint8_t* data, int sampleCount, int channels) {

    if (volume == 0.0f) return;
    // 将分贝值转换为线性增益：gain = 10^(dB/20)
    float linearGain;
    if (volume <= -100.0f) {
        linearGain = 0.0f; // 静音处理
    } else {
        linearGain = std::pow(10.0f, volume / 20.0f);
    }
    float* samples = reinterpret_cast<float*>(data);
    int totalSamples = sampleCount * channels;

    for (int i = 0; i < totalSamples; i++) {
        // 应用线性增益并进行削波保护
        samples[i] *= linearGain;
        
        // 简单削波保护，防止溢出 [-1.0, 1.0]
        if (samples[i] > 1.0f) {
            samples[i] = 1.0f;
        } else if (samples[i] < -1.0f) {
            samples[i] = -1.0f;
        }
    }
}



// 将解码得到的PCM累积并按固定1920采样/声道切片发送
int AudioDecoder::processPcmAndEmitFixedFrames(const uint8_t* interleavedPcm,
                                               int samplesPerChannel,
                                               int channels,
                                               int sampleRate)
{
    const int bytesPerSample = 4; // Float
    const int targetSamplesPerChannel = samplesPerChannelForTimestampFrame();
    const int chunkBytes = targetSamplesPerChannel * channels * bytesPerSample;
    const int inputBytes = samplesPerChannel * channels * bytesPerSample;

    // 如果声道变化，重置累积状态
    if (lastChannels_ != 0 && lastChannels_ != channels) {
        pendingInterleavedPcm_.clear();
        pendingSamplesPerChannel_ = 0;
    }
    lastChannels_ = channels;

    // 追加新数据
    pendingInterleavedPcm_.append(reinterpret_cast<const char*>(interleavedPcm), inputBytes);
    pendingSamplesPerChannel_ += samplesPerChannel;

    int emitted = 0;

    while (pendingSamplesPerChannel_ >= targetSamplesPerChannel) {
        QByteArray chunk = pendingInterleavedPcm_.left(chunkBytes);
        pendingInterleavedPcm_.remove(0, chunkBytes);
        pendingSamplesPerChannel_ -= targetSamplesPerChannel;

        AudioFrame frame;
        frame.data = chunk;
        frame.sampleRate = sampleRate;
        frame.channels = channels;
        frame.bitsPerSample = 32;
        frame.timestamp = ++lastTimestamp_ + AppConfigs::FIXED_DELAY_FRAMES;

        emit audioFrameReady(frame);
        emitted++;

        // ---- 主机发布：把播放头写入共享同步状态（跟随端在别处读取）----
        publishSyncState(true);


        // 与 TimestampGenerator 同速：等 clock 追到 lastTimestamp_，
        // 使 stamp(=lastTimestamp_+FIXED_DELAY) 相对 clock 稳定在约 +FIXED_DELAY，
        // 避免按缓存 lead 加减速造成 push 突发/停顿，拖垮级联唤醒的中间节点。
        while (isPlaying) {
            const qint64 clockTs = timestampGenerator_->getCurrentFrameCount();
            if (clockTs >= lastTimestamp_) {
                break;
            }
            QThread::msleep(1);
        }
        if (!isPlaying) {
            break;
        }
    }

    return emitted;
}



