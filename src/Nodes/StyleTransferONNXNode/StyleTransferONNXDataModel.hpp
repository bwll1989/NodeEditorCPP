#pragma once

#include "NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include <QtCore/QObject>
#include <iostream>
#include <QtConcurrent/QtConcurrent>
#include <opencv2/dnn.hpp>
#include <vector>
#include <QtCore/qglobal.h>
#include "PluginDefinition.hpp"

// 添加ONNX Runtime头文件
#include <onnxruntime_cxx_api.h>
#include <opencv2/opencv.hpp>
#include <memory>
#include <algorithm>

#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/ImageGpuUpload.h"
#include "Common/DataTypes/ImageReadback.h"
#include "TimestampGenerator/TimestampGenerator.hpp"
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <atomic>
using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;
using namespace std;

namespace
{
inline bool peekLatestInputTimestamp(const std::shared_ptr<ImageData>& input, qint64& timestamp)
{
    ImageFrame frame;
    if (!input || !getLatestImageFrame(input, frame) || frame.empty()) {
        return false;
    }
    timestamp = frame.timestamp;
    return true;
}

inline cv::Mat readInputMatForInference(const std::shared_ptr<ImageData>& input)
{
    ImageFrame frame;
    if (!input || !getLatestImageFrame(input, frame) || frame.empty()) {
        return {};
    }
    cv::Mat mat = ImageReadback::matFromFrame(frame);
    return mat.empty() ? cv::Mat{} : mat.clone();
}

inline void pushMatToRingBuffer(std::shared_ptr<ImageData>& outData,
                                std::shared_ptr<ImageTimestampRingQueue>& buffer,
                                qint64& lastPushed,
                                cv::Mat&& mat)
{
    if (mat.empty()) {
        return;
    }
    ensureImageDataBuffer(outData, buffer);
    const qint64 ts = TimestampGenerator::getInstance()->getCurrentFrameCount();
    pushFrameToImageBufferDedup(buffer, ImageFrame::fromMat(std::move(mat), ts), lastPushed);
}

inline void clearRingBufferOutput(std::shared_ptr<ImageData>& outData,
                                  std::shared_ptr<ImageTimestampRingQueue>& buffer,
                                  qint64& lastPushed)
{
    lastPushed = -1;
    ensureImageDataBuffer(outData, buffer);
    if (buffer) {
        buffer->clear();
    }
}
} // namespace

namespace Nodes
{
    class YoloDetectionONNXDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(bool enable READ enable WRITE setEnable NOTIFY enableChanged)
        public:
        YoloDetectionONNXDataModel()
        {
            InPortCount =1;
            OutPortCount=2;
            CaptionVisible=true;
            Caption=PLUGIN_NAME;
            WidgetEmbeddable= false;
            Resizable=false;
            PortEditable= false;
            m_outVariable=std::make_shared<VariableData>();
            ensureImageDataBuffer(m_outImage, m_outImageBuffer);
            model_path="./plugins/Models/AnimeGANv3_Hayao_36.onnx";
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "enable";
                AbstractDelegateModel::registerExternalBinding("/enable", this, b);
            }

        }

        ~YoloDetectionONNXDataModel() override
        {
            cancelPendingInference();
            disconnect(TimestampGenerator::getInstance(), nullptr, this, nullptr);
            GlobalEventBus::instance()->unsubscribe(this);
            m_ortSession.reset();
            m_sessionOptions.reset();
            m_ortEnv.reset();
        }

        QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
        {
            switch(portType)
            {
            case PortType::In:
                    return "IMAGE";
            case PortType::Out:
                    if (portIndex==0)
                        return "IMAGE "+QString::number(portIndex);
                    else
                        return "RESULT";
            default:
                return "";
            }

        }
        NodeDataType dataType(PortType portType, PortIndex portIndex) const override
        {
            // Q_UNUSED(portIndex);
            // Q_UNUSED(portType);
            switch(portType){
            case PortType::In:
                return ImageData().type();
            case PortType::Out:
                    if (portIndex==0)
                        return ImageData().type();
                    else
                        return VariableData().type();
            default:
                return ImageData().type();
            }
        }


        std::shared_ptr<NodeData> outData(PortIndex const port) override
        {
            Q_UNUSED(port);
            if (port ==0 )
                return m_outImage;
            else
                return m_outVariable;
        }

        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            if (portIndex != 0 || !data) {
                return;
            }
            m_inImage0 = std::dynamic_pointer_cast<ImageData>(data);
            m_lastSeenInputTimestamp = -1;
            if (!m_inImage0) {
                cancelPendingInference();
                clearRingBufferOutput(m_outImage, m_outImageBuffer, m_lastPushedTimestamp);
                return;
            }
            tryScheduleInference();
        }
       /**
     * @brief 性能优化的ONNX Runtime图像推理函数
     * @details 使用缓存的会话和预分配内存，优化图像预处理流程，支持CUDA加速
     */
    void tryScheduleInference()
    {
        if (!m_enable || !m_inImage0 || imageDataIsEmpty(m_inImage0)) {
            return;
        }

        if (!m_inferenceWatcher) {
            m_inferenceWatcher = new QFutureWatcher<void>(this);
            connect(m_inferenceWatcher, &QFutureWatcher<void>::finished, this, [this]() {
                tryScheduleInference();
            });
        }

        if (m_inferenceWatcher->isRunning()) {
            return;
        }

        qint64 latestTs = -1;
        if (!peekLatestInputTimestamp(m_inImage0, latestTs)) {
            return;
        }
        if (latestTs >= 0 && latestTs <= m_lastSeenInputTimestamp) {
            return;
        }

        const qint64 intervalMs = inferenceIntervalMs();
        if (m_inferenceTimer.isValid() && m_inferenceTimer.elapsed() < intervalMs) {
            return;
        }

        cv::Mat frame = readInputMatForInference(m_inImage0);
        if (frame.empty()) {
            return;
        }

        m_lastSeenInputTimestamp = latestTs;
        m_inferenceTimer.start();
        m_cancelRequested.store(false);

        auto future = QtConcurrent::run([this, frame = std::move(frame)]() mutable {
            runInferenceOnImage(std::move(frame));
        });
        m_inferenceWatcher->setFuture(future);
    }

    qint64 inferenceIntervalMs() const
    {
        return static_cast<qint64>(std::lround(1000.0 / std::max(1.0, m_maxFps)));
    }

    void runInferenceOnImage(cv::Mat inputImage)
    {
        if (inputImage.empty() || m_cancelRequested.load()) {
            return;
        }

        try {
            if (!initializeOnnxSession()) {
                return;
            }
            if (m_cancelRequested.load()) {
                return;
            }

            cv::resize(inputImage, m_resizedImage, m_modelInputSize, 0, 0, cv::INTER_LINEAR);
            cv::cvtColor(m_resizedImage, m_rgbImage, cv::COLOR_BGR2RGB);
            m_rgbImage.convertTo(m_rgbImage, CV_32F, 1.0 / 255.0);

            const int channelSize = m_modelInputSize.height * m_modelInputSize.width;
            std::vector<cv::Mat> channels(3);
            cv::split(m_rgbImage, channels);
            for (int c = 0; c < 3; ++c) {
                std::memcpy(m_inputBuffer.data() + c * channelSize,
                           channels[c].ptr<float>(),
                           channelSize * sizeof(float));
            }

            std::vector<int64_t> inputTensorShape = {1, m_modelInputSize.height, m_modelInputSize.width, 3};
            Ort::MemoryInfo memoryInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            Ort::Value inputTensor = Ort::Value::CreateTensor<float>(
                memoryInfo, m_inputBuffer.data(), m_inputBuffer.size(),
                inputTensorShape.data(), inputTensorShape.size());

            auto outputTensors = m_ortSession->Run(Ort::RunOptions{nullptr},
                                                 m_inputNames.data(), &inputTensor, 1,
                                                 m_outputNames.data(), m_outputNames.size());

            if (m_cancelRequested.load()) {
                return;
            }

            QVariantMap transferResults;
            cv::Mat resultImage = postProcessOnnxResults(
                outputTensors, inputImage, m_modelInputSize, transferResults);

            QMetaObject::invokeMethod(this, [this, resultImage = std::move(resultImage), transferResults]() mutable {
                m_outVariable = std::make_shared<VariableData>(transferResults);
                emit dataUpdated(1);
                pushMatToRingBuffer(m_outImage, m_outImageBuffer, m_lastPushedTimestamp, std::move(resultImage));
            }, Qt::QueuedConnection);
        } catch (const Ort::Exception& e) {
            qDebug() << "ONNX Runtime error:" << e.what();
            m_isModelInitialized = false;
        } catch (const std::exception& e) {
            qDebug() << "inference error:" << e.what();
        } catch (...) {
            qDebug() << "unknown error";
        }
    }

    void cancelPendingInference()
    {
        m_cancelRequested.store(true);
        if (m_inferenceWatcher && m_inferenceWatcher->isRunning()) {
            m_inferenceWatcher->waitForFinished();
        }
    }


    /**
     * @brief 风格迁移模型的输出结果处理函数
     * @param outputTensors ONNX Runtime的输出张量
     * @param originalImage 原始输入图像
     * @param inputSize 模型输入尺寸
     * @return 风格迁移后的图像
     */
    cv::Mat postProcessOnnxResults(std::vector<Ort::Value>& outputTensors,
                                   const cv::Mat& originalImage,
                                   const cv::Size& inputSize,
                                   QVariantMap& transferResults)
    {
        if (outputTensors.empty()) {
            qDebug() << "output tensor is empty";
            return originalImage;
        }

        try {
            // 获取输出张量数据
            const float* outputData = outputTensors[0].GetTensorMutableData<float>();
            auto outputShape = outputTensors[0].GetTensorTypeAndShapeInfo().GetShape();

            // 风格迁移模型输出格式通常为: [1, 3, H, W] (CHW格式)
            if (outputShape.size() != 4 || outputShape[3] != 3 || outputShape[1]*outputShape[2] == 0) {
                qDebug() << "unsupported output tensor shape, expected 1x3xHxW";
                return originalImage;
            }

            const int channels = static_cast<int>(outputShape[3]);
            const int height = static_cast<int>(outputShape[1]);
            const int width = static_cast<int>(outputShape[2]);
            const int channelSize = height * width;

            // 创建输出图像矩阵
            cv::Mat outputImage(height, width, CV_32FC3);
            
            // 从CHW格式转换为HWC格式
            std::vector<cv::Mat> channels_mat(3);
            for (int c = 0; c < 3; ++c) {
                channels_mat[c] = cv::Mat(height, width, CV_32F, 
                    const_cast<float*>(outputData + c * channelSize));
            }
            
            // 合并通道 (CHW -> HWC)
            cv::merge(channels_mat, outputImage);
            
            // 反归一化：从[0,1]范围转换到[0,255]
            outputImage *= 255.0f;
            
            // 确保像素值在有效范围内
            cv::threshold(outputImage, outputImage, 255.0, 255.0, cv::THRESH_TRUNC);
            cv::threshold(outputImage, outputImage, 0.0, 0.0, cv::THRESH_TOZERO);
            
            // 转换为8位图像
            cv::Mat result;
            outputImage.convertTo(result, CV_8UC3);
            
            // 如果输出尺寸与原图不同，调整到原图尺寸
            if (result.size() != originalImage.size()) {
                cv::resize(result, result, originalImage.size(), 0, 0, cv::INTER_LINEAR);
            }
            
            // 转换颜色空间 (RGB -> BGR，因为OpenCV使用BGR)
            cv::cvtColor(result, result, cv::COLOR_RGB2BGR);
            
            transferResults["status"] = "success";
            transferResults["input_size"] = QString("%1x%2").arg(originalImage.cols).arg(originalImage.rows);
            transferResults["output_size"] = QString("%1x%2").arg(result.cols).arg(result.rows);
            transferResults["model_input_size"] = QString("%1x%2").arg(inputSize.width).arg(inputSize.height);
            transferResults["timestamp"] = QDateTime::currentMSecsSinceEpoch();

            return result;
            
        } catch (const std::exception& e) {
            qDebug() << "style-transfer postprocess error:" << e.what();
            
            transferResults["status"] = "error";
            transferResults["error_message"] = QString::fromStdString(e.what());
            transferResults["timestamp"] = QDateTime::currentMSecsSinceEpoch();

            return originalImage;
        }
    }


        /**
         * @brief 保存节点配置
         * @details 保存置信度阈值、类别选择和启用状态到JSON对象
         * @return 包含节点配置的JSON对象
         */
        QJsonObject save() const override
        {
            QJsonObject modelJson1;
            QJsonObject modelJson = NodeDelegateModel::save();
            // 保存启用状态
            modelJson1["enabled"] = m_enable;
            
            modelJson["values"] = modelJson1;
            return modelJson;
        }

        /**
         * @brief 加载节点配置
         * @details 从JSON对象加载置信度阈值、类别选择和启用状态
         * @param p 包含节点配置的JSON对象
         */
        void load(const QJsonObject &p) override
        {
            QJsonValue v = p["values"];
            if (!v.isUndefined() && v.isObject()) {
                QJsonObject values = v.toObject();
                // 加载启用状态
                if (values.contains("enabled")) {
                    bool enabled = values["enabled"].toBool(true);
                    setEnable(enabled);
                }
            }
        }

    /**
     * @brief 初始化ONNX Runtime会话
     * @details 创建并配置ONNX Runtime环境，支持CUDA加速，只在模型路径改变时重新初始化
     * @return 初始化是否成功
     */
    bool initializeOnnxSession()
    {
        try {
            // 检查是否需要重新初始化
            if (m_isModelInitialized && m_cachedModelPath == model_path) {
                return true;
            }

            // 验证模型文件
            QFileInfo modelFile(model_path);
            if (!modelFile.exists()) {
                qDebug() << "model file not found:" << model_path;
                return false;
            }

            // 重置状态
            m_isModelInitialized = false;
            m_inputNames.clear();
            m_outputNames.clear();
            m_inputNamesPtr.clear();
            m_outputNamesPtr.clear();

            // 创建ONNX Runtime环境（只创建一次）
            if (!m_ortEnv) {
                m_ortEnv = std::make_unique<Ort::Env>(OrtLoggingLevel::ORT_LOGGING_LEVEL_WARNING, "ImageONNX");
            }

            // 创建会话选项
            m_sessionOptions = std::make_unique<Ort::SessionOptions>();

            // 优化设置
            m_sessionOptions->SetInterOpNumThreads(std::thread::hardware_concurrency());
            m_sessionOptions->SetIntraOpNumThreads(std::thread::hardware_concurrency());
            m_sessionOptions->SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
            m_sessionOptions->SetExecutionMode(ExecutionMode::ORT_PARALLEL);

            // 配置CUDA（如果可用）
            m_useCuda = false;
            try {
                auto providers = Ort::GetAvailableProviders();
                for (const auto& provider : providers) {
                    if (provider == "CUDAExecutionProvider") {
                        OrtCUDAProviderOptions cuda_options{};
                        cuda_options.device_id = 0;
                        cuda_options.cudnn_conv_algo_search = OrtCudnnConvAlgoSearchExhaustive;
                        cuda_options.arena_extend_strategy = 1;  // 启用内存池扩展
                        cuda_options.do_copy_in_default_stream = 1;
                        cuda_options.gpu_mem_limit = SIZE_MAX;  // 不限制GPU内存

                        m_sessionOptions->AppendExecutionProvider_CUDA(cuda_options);
                        m_useCuda = true;
                        qDebug() << "using CUDA execution provider";
                        break;
                    }
                }
            } catch (const std::exception& e) {
                qDebug() << "CUDA config failed, using CPU:" << e.what();
            }

            // 创建会话
            m_ortSession = std::make_unique<Ort::Session>(*m_ortEnv, model_path.toStdWString().c_str(), *m_sessionOptions);

            // 获取输入输出信息
            Ort::AllocatorWithDefaultOptions allocator;

            // 缓存输入信息
            size_t numInputNodes = m_ortSession->GetInputCount();
            for (size_t i = 0; i < numInputNodes; i++) {
                auto inputNamePtr = m_ortSession->GetInputNameAllocated(i, allocator);
                m_inputNames.push_back(inputNamePtr.get());
                m_inputNamesPtr.push_back(std::move(inputNamePtr));
            }

            // 缓存输出信息
            size_t numOutputNodes = m_ortSession->GetOutputCount();
            for (size_t i = 0; i < numOutputNodes; i++) {
                auto outputNamePtr = m_ortSession->GetOutputNameAllocated(i, allocator);
                m_outputNames.push_back(outputNamePtr.get());
                m_outputNamesPtr.push_back(std::move(outputNamePtr));
            }

            // 预分配输入缓冲区
            const size_t inputTensorSize = 1 * 3 * m_modelInputSize.height * m_modelInputSize.width;
            m_inputBuffer.resize(inputTensorSize);

            // 预分配图像缓冲区
            m_resizedImage = cv::Mat(m_modelInputSize, CV_8UC3);
            m_rgbImage = cv::Mat(m_modelInputSize, CV_32FC3);

            m_isModelInitialized = true;
            m_cachedModelPath = model_path;

            qDebug() << "ONNX Runtime session initialized, CUDA:" << m_useCuda;
            return true;

        } catch (const Ort::Exception& e) {
            qDebug() << "ONNX Runtime init error:" << e.what();
            return false;
        } catch (const std::exception& e) {
            qDebug() << "init error:" << e.what();
            return false;
        }
    }
    bool enable() const { return m_enable; }

    void setEnable(bool enable) {
        if (m_enable != enable) {
            m_enable = enable;
            emit enableChanged();
            if (!m_enable) {
                cancelPendingInference();
                clearRingBufferOutput(m_outImage, m_outImageBuffer, m_lastPushedTimestamp);
                m_outVariable = std::make_shared<VariableData>();
                emit dataUpdated(1);
                return;
            }
            m_lastSeenInputTimestamp = -1;
            tryScheduleInference();
        }
    }
        /**
         * @brief 在模型准备就绪后订阅事件总线
         */
        void afterModelReady() override {
            AbstractDelegateModel::afterModelReady();
            ImageGpuUpload::instance().warmup();
            auto bus = GlobalEventBus::instance();
            bus->subscribe(makeFullOscAddress("/enable"), this, SLOT(onGlobalEvent(GlobalEvent)));

            connect(TimestampGenerator::getInstance(),
                    &TimestampGenerator::frameCountUpdated,
                    this,
                    [this](qint64) { tryScheduleInference(); },
                    Qt::QueuedConnection);
        }

private Q_SLOTS:

        /**
         * @brief 全局事件回调：处理/index
         */
        void onGlobalEvent(const GlobalEvent& ev) {
            if (ev.kind != GlobalEventKind::Command) return;
            QString localPath = ev.address.mid(ev.address.lastIndexOf("/") + 1);
            if (localPath == "enable") {
                setEnable(ev.payload.toBool());
            }
        }
    signals:
        void enableChanged();

    private:
        QFutureWatcher<void>* m_inferenceWatcher = nullptr;
        std::shared_ptr<ImageData> m_inImage0;
        std::shared_ptr<VariableData> m_outVariable;
        std::shared_ptr<ImageData> m_outImage;
        std::shared_ptr<ImageTimestampRingQueue> m_outImageBuffer;
        qint64 m_lastPushedTimestamp = -1;
        qint64 m_lastSeenInputTimestamp = -1;
        QElapsedTimer m_inferenceTimer;
        double m_maxFps = 15.0;
        std::atomic<bool> m_cancelRequested{false};
        QString model_path;
         // ONNX Runtime缓存资源
        std::unique_ptr<Ort::Env> m_ortEnv;
        std::unique_ptr<Ort::Session> m_ortSession;
        std::unique_ptr<Ort::SessionOptions> m_sessionOptions;
        std::vector<const char*> m_inputNames;
        std::vector<const char*> m_outputNames;
        std::vector<Ort::AllocatedStringPtr> m_inputNamesPtr;
        std::vector<Ort::AllocatedStringPtr> m_outputNamesPtr;
        
        // 预分配的内存缓冲区
        std::vector<float> m_inputBuffer;
        cv::Mat m_resizedImage;
        cv::Mat m_rgbImage;
        
        // 模型信息缓存
        cv::Size m_modelInputSize{720, 720};
        bool m_isModelInitialized = false;
        QString m_cachedModelPath;
        bool m_useCuda = false;
        bool m_enable = false;
    };
}
