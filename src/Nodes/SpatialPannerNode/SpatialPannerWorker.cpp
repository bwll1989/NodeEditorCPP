#include "SpatialPannerWorker.hpp"
#include "TimestampGenerator/AudioThreadRealtime.hpp"
#include <QtGlobal>
#include <algorithm>
#include <cmath>

namespace Nodes
{
    namespace
    {
        constexpr double kMuteFloorLinear = 1e-3;
        constexpr int kSampleRate = 48000;
    }

    SpatialPannerWorker::SpatialPannerWorker(QObject* parent)
        : QObject(parent)
    {}

    SpatialPannerWorker::~SpatialPannerWorker()
    {
        stopProcessing();
    }

    void SpatialPannerWorker::unregisterInputWaiterLocked()
    {
        if (_inputBuffer) {
            _inputBuffer->unregisterFrameWaiter(&_tickWaiter);
        }
    }

    void SpatialPannerWorker::startProcessing()
    {
        {
            QMutexLocker locker(&_mutex);
            if (_isProcessing) {
                qDebug() << "SpatialPannerWorker: Already processing, ignoring duplicate call";
                return;
            }
            _isProcessing = true;
            _lastProcessedByOutput.assign(_outputBuffers.size(), 0);
            _deferredEmptyTsByOutput.assign(_outputBuffers.size(), 0);
            if (_inputBuffer) {
                _inputBuffer->registerFrameWaiter(&_tickWaiter);
            }
        }

        _stopRequested.store(false, std::memory_order_release);
        _tickWaiter.reset();
        _audioThread = std::thread([this]() { audioLoop(); });
        emit processingStatusChanged(true);
    }

    void SpatialPannerWorker::stopProcessing()
    {
        _stopRequested.store(true, std::memory_order_release);
        {
            QMutexLocker locker(&_mutex);
            unregisterInputWaiterLocked();
        }
        _tickWaiter.requestStop();

        if (_audioThread.joinable()) {
            if (_audioThread.get_id() != std::this_thread::get_id()) {
                _audioThread.join();
            } else {
                _audioThread.detach();
            }
        }

        QMutexLocker locker(&_mutex);
        if (!_isProcessing) {
            return;
        }
        _isProcessing = false;
        emit processingStatusChanged(false);
    }

    void SpatialPannerWorker::audioLoop()
    {
        AudioThreadRealtimeGuard realtimeGuard(L"Pro Audio");
        while (!_stopRequested.load(std::memory_order_acquire)
               && !_tickWaiter.isStopRequested()) {
            _tickWaiter.wait(20);
            if (_stopRequested.load(std::memory_order_acquire)
                || _tickWaiter.isStopRequested()) {
                break;
            }
            processCurrentFrame();
        }
    }

    void SpatialPannerWorker::initializeBuffers(int outputCount)
    {
        QMutexLocker locker(&_mutex);
        outputCount = qMax(1, outputCount);

        std::vector<std::shared_ptr<AudioTimestampRingQueue>> oldOutputs = std::move(_outputBuffers);
        _outputBuffers.resize(static_cast<size_t>(outputCount));
        for (int i = 0; i < outputCount; ++i) {
            if (i < static_cast<int>(oldOutputs.size()) && oldOutputs[static_cast<size_t>(i)]) {
                _outputBuffers[static_cast<size_t>(i)] = oldOutputs[static_cast<size_t>(i)];
            } else {
                _outputBuffers[static_cast<size_t>(i)] = std::make_shared<AudioTimestampRingQueue>();
            }
        }

        _targetGains.assign(static_cast<size_t>(outputCount), 0.0f);
        _currentGains.assign(static_cast<size_t>(outputCount), 0.0f);
        _lastProcessedByOutput.assign(static_cast<size_t>(outputCount), 0);
        _deferredEmptyTsByOutput.assign(static_cast<size_t>(outputCount), 0);
    }

    void SpatialPannerWorker::setInputBuffer(std::shared_ptr<AudioTimestampRingQueue> buffer)
    {
        QMutexLocker locker(&_mutex);
        if (_inputBuffer) {
            _inputBuffer->unregisterFrameWaiter(&_tickWaiter);
        }
        _inputBuffer = buffer;
        if (_inputBuffer && _isProcessing) {
            _inputBuffer->registerFrameWaiter(&_tickWaiter);
        }
    }

    void SpatialPannerWorker::setSourcePosition(double x, double y, double z)
    {
        QMutexLocker locker(&_mutex);
        _sourceX = x;
        _sourceY = y;
        _sourceZ = z;
    }

    void SpatialPannerWorker::setGains(const std::vector<float>& gains, double smooth)
    {
        QMutexLocker locker(&_mutex);
        _targetGains = gains;
        _currentGains.resize(_targetGains.size(), 0.0f);
        _smooth = qBound(0.0, smooth, 1.0);
    }

    std::shared_ptr<AudioTimestampRingQueue> SpatialPannerWorker::getOutputBuffer(int port)
    {
        if (port >= 0 && port < static_cast<int>(_outputBuffers.size())) {
            return _outputBuffers[static_cast<size_t>(port)];
        }
        return nullptr;
    }

    void SpatialPannerWorker::processAudioData()
    {
        processCurrentFrame();
    }

    void SpatialPannerWorker::processCurrentFrame()
    {
        std::shared_ptr<AudioTimestampRingQueue> input;
        std::vector<std::shared_ptr<AudioTimestampRingQueue>> outputs;
        std::vector<float> gains;
        std::vector<qint64> lastByOut;
        std::vector<qint64> deferredByOut;
        {
            QMutexLocker locker(&_mutex);
            if (!_isProcessing || !_inputBuffer || _outputBuffers.empty()) {
                return;
            }
            input = _inputBuffer;
            outputs = _outputBuffers;
            if (_targetGains.size() != outputs.size()) {
                _targetGains.assign(outputs.size(), 0.0f);
                _currentGains.assign(outputs.size(), 0.0f);
            }

            // 一阶增益平滑：每处理一帧推进一次
            const double s = _smooth;
            for (size_t i = 0; i < _currentGains.size(); ++i) {
                const float target = _targetGains[i];
                _currentGains[i] += (target - _currentGains[i]) * static_cast<float>(s);
                if (std::abs(_currentGains[i]) < 1e-6f) {
                    _currentGains[i] = 0.0f;
                }
            }
            gains = _currentGains;

            if (_lastProcessedByOutput.size() != outputs.size()) {
                _lastProcessedByOutput.assign(outputs.size(), 0);
            }
            if (_deferredEmptyTsByOutput.size() != outputs.size()) {
                _deferredEmptyTsByOutput.assign(outputs.size(), 0);
            }
            lastByOut = _lastProcessedByOutput;
            deferredByOut = _deferredEmptyTsByOutput;
        }

        const qint64 clockTs = TimestampGenerator::getInstance()->getCurrentFrameCount();
        bool anyProgress = false;
        const int outCount = static_cast<int>(outputs.size());
        for (int out = 0; out < outCount; ++out) {
            int maxFrames = 2;
            if (clockTs > lastByOut[static_cast<size_t>(out)] + 2) {
                maxFrames = static_cast<int>(
                    qMin<qint64>(8, clockTs - lastByOut[static_cast<size_t>(out)]));
            }
            if (processOutputMix(out, input, outputs, gains,
                                 lastByOut[static_cast<size_t>(out)],
                                 deferredByOut[static_cast<size_t>(out)],
                                 clockTs, maxFrames) > 0) {
                anyProgress = true;
            }
        }

        {
            QMutexLocker locker(&_mutex);
            _lastProcessedByOutput = std::move(lastByOut);
            _deferredEmptyTsByOutput = std::move(deferredByOut);
        }
    }

    int SpatialPannerWorker::processOutputMix(
        int out,
        const std::shared_ptr<AudioTimestampRingQueue>& input,
        const std::vector<std::shared_ptr<AudioTimestampRingQueue>>& outputs,
        const std::vector<float>& gains,
        qint64& inoutLastTs,
        qint64& inoutDeferredEmptyTs,
        qint64 clockTs,
        int maxFramesPerWake)
    {
        if (out < 0 || out >= static_cast<int>(outputs.size()) || !outputs[static_cast<size_t>(out)]) {
            return 0;
        }
        if (out >= static_cast<int>(gains.size())) {
            return 0;
        }
        const float gain = gains[static_cast<size_t>(out)];
        if (!input || !input->isActive()) {
            return 0;
        }

        const size_t frameSize = static_cast<size_t>(
            TimestampGenerator::getInstance()->getSamplesPerFrame(kSampleRate));
        if (frameSize == 0) {
            return 0;
        }

        // 单源追帧：tip 未到只等；冻住过久不拖整路
        constexpr qint64 kTipStaleFrames = 16;
        const int delayFrames = TimestampGenerator::getInstance()->getAudioOutputDelayFrames();
        const qint64 tipLatest = input->latestTimestamp();
        const bool haveTip = tipLatest > 0
            && !(clockTs > tipLatest && (clockTs - tipLatest) > kTipStaleFrames);

        qint64 cursor = inoutLastTs;
        if (cursor <= 0 || cursor < clockTs - 64) {
            cursor = clockTs - 1;
        }

        int processedCount = 0;
        int holeSkips = 0;
        while (processedCount < maxFramesPerWake) {
            const qint64 nextTs = cursor + 1;
            if (!haveTip || nextTs > tipLatest) {
                break;
            }

            AudioFrame inFrame;
            const bool got = input->getFrameByTimestamp(nextTs, inFrame)
                && inFrame.timestamp == nextTs
                && !inFrame.data.isEmpty();

            if (!got) {
                if (inoutDeferredEmptyTs != nextTs) {
                    inoutDeferredEmptyTs = nextTs;
                    break; // 第一次缺：等
                }
                inoutDeferredEmptyTs = 0;
                cursor = nextTs; // 二次缺：跳戳不 push
                if (++holeSkips > 16) {
                    break;
                }
                continue;
            }
            inoutDeferredEmptyTs = 0;

            int sampleRate = inFrame.sampleRate > 0 ? inFrame.sampleRate : kSampleRate;
            AudioFrame outputFrame;
            outputFrame.timestamp = nextTs + delayFrames;
            outputFrame.sampleRate = sampleRate;
            outputFrame.channels = 1;
            outputFrame.bitsPerSample = 32;
            outputFrame.data.resize(static_cast<int>(frameSize * sizeof(float)));
            float* dst = reinterpret_cast<float*>(outputFrame.data.data());

            const float* src = reinterpret_cast<const float*>(inFrame.data.constData());
            const size_t available = inFrame.data.size() / sizeof(float);
            const size_t n = qMin(frameSize, available);
            for (size_t s = 0; s < frameSize; ++s) {
                float v = (s < n) ? src[s] * gain : 0.0f;
                if (v > 1.0f) {
                    v = 1.0f;
                } else if (v < -1.0f) {
                    v = -1.0f;
                }
                dst[s] = v;
            }

            outputs[static_cast<size_t>(out)]->pushFrame(outputFrame);
            cursor = nextTs;
            ++processedCount;
        }

        if (processedCount > 0) {
            inoutLastTs = cursor;
        }
        return processedCount;
    }
}
