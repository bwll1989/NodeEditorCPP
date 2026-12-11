#pragma once
#include <QDebug>
#include <queue>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <QtCore/QObject>
#include "QJsonObject"
#include "Common/DataTypes/AudioData.h"  // 确保包含此头文件
#include "Common/DataTypes/SyncData.h"   // 节点间同步载体（SyncSharedState 共享句柄）
#include "Common/Devices/TimestampGenerator/TimestampGenerator.hpp"  // 添加时间戳生成器头文件
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
}
#include <iostream>
#include <QObject>
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <portaudio.h>
#include <QDateTime>
#include <QByteArray>


class AudioDecoder : public QThread {
Q_OBJECT

public:
    // 在构造函数中添加新的成员变量初始化
    explicit AudioDecoder(QObject *parent = nullptr);

    ~AudioDecoder();
    /**
     * @brief 初始化ffmpeg
     * @param filePath
     * @return 返回音频参数
     */
    QJsonObject* initializeFFmpeg(const QString &filePath);

    /**
     * @brief 开始播放音频，从当前起始位置（默认 0，可由 seekTo 设置）解码
     */
    void startPlay();
    
    /**
     * @brief 停止解码
     * @param resetPosition true 时将起始位置复位到 0（用户停止 / EOF）；false 保留当前 seek（便于重新 startPlay）
     */
    void stopPlay(bool resetPosition = true) ;

    /**
     * @brief 轻量停止（协议 v3 沿路径专用）：锁内置停+定格记账，µs 级返回
     *
     * 与 stopPlay 的区别：不 wait 解码线程（run 循环见 isPlaying=false
     * 自行退出）、不清 PCM 缓冲不 flush 不回卷文件——缓冲内音频自然
     * 放完后静音（≤缓冲时长）。定格位置由调用方传入（DataModel 层
     * m_progress*dur），恢复 startPlay 从此续播。仍会定格发布
     * （publisher 端口非空时，沿级联依赖 write 的翻转检测）。
     * @param freezeSec 定格位置（秒），<0 表示不改起点记账
     */
    void stopPlayLight(double freezeSec = -1.0);
    
    /**
     * @brief 跳转到指定时间（秒）。未播放时作为下次 startPlay 起点；播放中则尽快生效
     */
    void seekTo(double sec);

    /**
     * @brief 当前起始/定位时间（秒）
     */
    double startPositionSec() const;

    /**
     * @brief 媒体总时长（秒），未初始化则为 0
     */
    double durationSec() const;

    /**
     * @brief 设置音量
     * @param vol 音量值 (dB)
     */
    void setVolume(double vol) ;
    
    /**
     * @brief 获取当前音量
     * @return 当前音量值 (dB)
     */
    float getVolume() const ;
    
    /**
     * @brief 设置循环播放
     * @param loop 是否循环播放
     */
    void setLooping(bool loop) ;

    /**
     * @brief 获取循环播放状态
     * @return 是否循环播放
     */
    bool getLooping() const ;

    /**
     *
     */
    bool getPlaying() const;

    /**
     * @brief 标记从机角色（SyncData v2：位置纠偏决策已上收 SyncFollowerBase，
     *        引擎只保留「从机模式下禁用本地回绕」的角色标记——从机+Loop 时
     *        EOF 按自然结束处理，防解码线程退出后从机卡死）。
     * @param linked true=挂接 v2 跟随通道（DataModel attach 时置位）
     */
    void setFollowerLinked(bool linked);

    /**
     * @brief 设置同步发布状态（主机角色）。播放中每个固定切片（约40ms）
     *        将当前播放位置+全局帧锚点写入共享状态，供下游跟随节点读取。
     * @param pub 共享同步状态（nullptr 关闭发布）
     */
    void setSyncPublisher(std::shared_ptr<NodeDataTypes::SyncSharedState> pub);

signals:
    void audioFrameReady(AudioFrame frame);
    void playbackProgress(double currentSec, double totalSec);
    void playbackFinished();
    /**
     * @brief 【v2 伺服专用】引擎实时位（每固定切片≈40ms，解码线程发射）。
     *        专供 DataModel 上报 committed（伺服基准新鲜度保障），与 0.1s
     *        节流的 UI 进度 playbackProgress 分离。2026-12-12 顿挫回归修复：
     *        committed 曾唯一走 0.1s 节流的 UI 进度——committed 每 100ms 才
     *        步进，err=源连续外推−committed 锯齿约半数时间超 2 帧(80ms)
     *        Seek 阈值 → Seek 每 200ms 全量 flush = 节奏性顿挫。
     */
    void enginePositionChanged(double sec);

public slots:
    /**
     * @brief 处理音频帧，支持动态通道数，使用内存块拷贝优化的音频通道分离
     * @param frame 音频帧数据
     */
    void handleAudioFrame(AudioFrame frame) ;

    /**
     *
     * @param index
     * @return
     */
    std::shared_ptr<AudioTimestampRingQueue> getAudioBuffer(int index);
protected:
    void run() override ;

private:
    /**
     * @brief 播放音频（支持预缓冲策略）
     * 前20帧快速填充，之后保持正常播放速度
     */
    void playAudio() ;

    void cleanupFFmpeg();
    /**
     * @brief 应用音量到音频数据
     * @param data 音频数据指针
     * @param sampleCount 采样数量
     * @param channels 声道数
     */
    void applyVolume(uint8_t* data, int sampleCount, int channels) ;


    // 将解码得到的PCM累积并按固定1920采样/声道切片发送
    int processPcmAndEmitFixedFrames(const uint8_t* interleavedPcm,
                                     int samplesPerChannel,
                                     int channels,
                                     int sampleRate);

    /**
     * @brief 将文件指针定位到指定秒；调用方需已持有 mutex（除 play 线程内直接调用外）
     */
    bool seekFileToSec(double sec);

    /**
     * @brief 清空 PCM 累积缓冲与通道环形队列（停止/seek 时调用）
     */
    void clearPcmAndChannelBuffers();

    /**
     * @brief 主机发布：把当前播放头写入共享状态（播放线程调用）
     */
    void publishSyncState(bool playing);

 
    
    // 添加新的成员变量
    AVFormatContext *formatContext = nullptr;
    AVCodecContext *codecContext = nullptr;
    const AVCodec *codec;
    AVFrame *audioFrame;
    AVPacket *packet;
    SwrContext *swrContext;
    // 时间戳生成器相关
    TimestampGenerator* timestampGenerator_;  // 全局时间戳生成器实例
    int audioStreamIndex = -1;
    int64_t decodedFrames;
    uint8_t *resampledBuffer;
    QMutex mutex;
    QWaitCondition condition;
    bool isPlaying;             //播放标志位
    bool isLooping = false;  // 循环播放标志
    float volume = 0.0f;     // 音量控制 (0.0 - 1.0)
    std::map<int, std::shared_ptr<AudioTimestampRingQueue>> channelAudioBuffers;  // 动态通道环形缓冲区

    // 固定帧大小切片的累积缓冲（Float32交织）
    QByteArray pendingInterleavedPcm_;
    int pendingSamplesPerChannel_ = 0;
    int lastChannels_ = 0;
    qint64 lastTimestamp_ = 0;

    double m_durationSec = 0.0;       // 媒体总时长
    double m_startPositionSec = 0.0;  // 下次 startPlay / 当前定位
    double m_pendingSeekSec = -1.0;   // >=0 表示播放线程需执行的 seek

    // ---- 节点间同步（SyncData 体系）----
    std::shared_ptr<NodeDataTypes::SyncSharedState> syncPublisher_;  // 主机：对外发布播放头
    QMutex syncPtrMutex_;             // 保护发布状态指针的跨线程交换
    double syncAnchorSec_ = 0.0;      // 锚定位置：syncAnchorTick_ 时刻解码所处的文件位置（秒）
    qint64 syncAnchorTick_ = 0;       // 锚定时刻的全局帧计数（与 positionSec 配对外推）
    bool m_pendingAnchorRecalib = false; // seek 后待用首个解码 packet.pts 重锚（消除 BACKWARD 落点误差）

    /** @brief 从机角色标记（v2：仅用于禁用本地回绕；atomic 跨线程读写） */
    bool isFollowerLinked();

    std::atomic<bool> m_followerLinked_{false};   ///< 从机角色标记（DataModel attach/detach 维护）
};
