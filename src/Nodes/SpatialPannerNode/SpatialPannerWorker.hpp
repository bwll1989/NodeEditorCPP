#pragma once

#include <QObject>
#include <QMutex>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "Common/DataTypes/AudioTimestampRingQueue.h"
#include "TimestampGenerator/TimestampGenerator.hpp"

namespace Nodes
{
    /**
     * @brief 空间音频渲染工作线程（DBAP 增益 × 单声道输入 → N 路输出）。
     *
     * 追帧骨架移植自 AudioMatrixWorker（各输出口跟随输入追帧、缺帧 defer 一次、
     * 实时线程守护），差异：
     *  - 固定 1 路音频输入；输出数 = 扬声器数
     *  - 增益向量由 DBAP 每帧根据声源位置求解，并做一阶平滑（防咔哒声）
     *  - 声源位置与增益向量在工作线程内保存，GUI 线程经 setSourcePosition 写入
     */
    class SpatialPannerWorker : public QObject
    {
        Q_OBJECT

    public:
        explicit SpatialPannerWorker(QObject* parent = nullptr);
        ~SpatialPannerWorker() override;

        std::shared_ptr<AudioTimestampRingQueue> getOutputBuffer(int port);

    public slots:
        void startProcessing();
        void stopProcessing();
        void processAudioData();

        /** 输出通道数 = 扬声器数。重建输出缓冲（保留已有 buffer 对象）。 */
        void initializeBuffers(int outputCount);

        /** 输入音频环形缓冲（端口 0）。 */
        void setInputBuffer(std::shared_ptr<AudioTimestampRingQueue> buffer);

        /** 声源世界坐标（米）。GUI 线程写入，工作线程读取。 */
        void setSourcePosition(double x, double y, double z);

        /**
         * 当前扬声器增益（线性）+ 平滑系数。gain[i] 走一阶低通：
         *   cur += (target - cur) * smooth
         * smooth=1 表示不平滑；典型 0.2~0.5（5~20ms @ 48kHz 帧）。
         */
        void setGains(const std::vector<float>& gains, double smooth);

    signals:
        void processingStatusChanged(bool isProcessing);

    private:
        void audioLoop();
        void processCurrentFrame();
        int processOutputMix(int out,
                             const std::shared_ptr<AudioTimestampRingQueue>& input,
                             const std::vector<std::shared_ptr<AudioTimestampRingQueue>>& outputs,
                             const std::vector<float>& gains,
                             qint64& inoutLastTs,
                             qint64& inoutDeferredEmptyTs,
                             qint64 clockTs,
                             int maxFramesPerWake);
        void unregisterInputWaiterLocked();

        std::shared_ptr<AudioTimestampRingQueue> _inputBuffer;
        std::vector<std::shared_ptr<AudioTimestampRingQueue>> _outputBuffers;

        // 工作线程私有：增益目标 + 平滑后的当前值
        std::vector<float> _targetGains;
        std::vector<float> _currentGains;
        double _smooth = 1.0;
        double _sourceX = 0.0;
        double _sourceY = 0.0;
        double _sourceZ = 0.0;

        std::vector<qint64> _lastProcessedByOutput;
        std::vector<qint64> _deferredEmptyTsByOutput;
        QMutex _mutex;
        bool _isProcessing = false;

        AudioTickWaiter _tickWaiter;
        std::atomic<bool> _stopRequested{ false };
        std::thread _audioThread;
    };
}
