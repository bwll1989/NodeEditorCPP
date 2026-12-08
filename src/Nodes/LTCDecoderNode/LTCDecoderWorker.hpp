#pragma once

#include <QObject>
#include <QThread>
#include <QTimer>
#include <QMutex>
#include <QWaitCondition>
#include "NodeDataList.hpp"
#include "Common/Devices/LtcDecoder/ltcdecoder.h"
#include "Common/AppConfig/TimeCodeDefines.h"

namespace Nodes
{
    /**
     * @brief LTC解码工作线程类
     * 负责在独立线程中处理音频数据解码
     */
    class LTCDecoderWorker : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造函数
         * @param parent 父对象
         */
        explicit LTCDecoderWorker(QObject *parent = nullptr);
        
        /**
         * @brief 析构函数
         */
        ~LTCDecoderWorker();

    public slots:
        /**
         * @brief 设置音频缓冲区
         * @param audioBuffer 共享音频缓冲区
         */
        void setAudioBuffer(std::shared_ptr<AudioTimestampRingQueue> audioBuffer);
        /**
         * @brief 开始处理音频数据
         */
        void startProcessing();
        
        /**
         * @brief 停止处理音频数据
         */
        void stopProcessing();
        
        /**
         * @brief 处理音频数据的主循环
         */
        void processAudioData();
        /**
         * 按全局帧计数驱动的解码槽函数
         * - 由 TimestampGenerator::frameCountUpdated 信号触发
         * - 避免固定周期轮询，确保与系统统一时钟对齐
         * @param frameCount 当前全局帧计数
         */
        void onFrameTick(qint64 frameCount);

    signals:
        /**
         * @brief 解码到新的时间码帧信号
         * @param frame 时间码帧数据
         * @param blockTimestamp 帧所属音频块的全局时间戳（块戳=喂块时刻
         *        全局帧计数+FIXED_DELAY）——【2026-12-08 锚点精确化】
         *        SyncSharedState.write 的锚点改用块戳而非 GUI 处理时刻：
         *        newFrame 经 queued 信号到主线程，GUI 繁忙时帧事件积压
         *        延迟到达，用处理时刻当锚点会让 SyncSharedState 外推基线
         *        系统性回跳（跟随端误判"源回退"→ 假 seek 往返抖动）。
         *        块戳在喂块线程记录，与解码帧一一对应，无排队抖动。
         */
        void timeCodeFrameDecoded(TimeCodeFrame frame, qint64 blockTimestamp);
        
        /**
         * @brief 处理状态变化信号
         * @param isProcessing 是否正在处理
         */
        void processingStatusChanged(bool isProcessing);

    private slots:
        /**
         * @brief LTC解码器新帧槽函数
         * @param frame 解码得到的时间码帧
         */
        void onLtcDecoderNewFrame(TimeCodeFrame frame);

    private:
        LtcDecoder* _ltcDecoder;                                        ///< LTC解码器
        std::shared_ptr<AudioTimestampRingQueue> _audioBuffer;          ///< 音频缓冲区
        QMutex _mutex;                                                  ///< 互斥锁
        bool _isProcessing;                                             ///< 处理状态标志
        qint64 _lastProcessedTimestamp;                                 ///< 上次处理的时间戳
        /// 最近一次喂入解码器的音频块时间戳（块戳；LTC 帧从该块音频解出，
        /// newFrame 信号配对携带——SyncSharedState 锚点用，见信号注释）
        qint64 _currentBlockTimestamp = 0;
    };
}
