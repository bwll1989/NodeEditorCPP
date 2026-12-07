#pragma once


#include "NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include <QtCore/QObject>
#include <QtCore/QTimer>
#include <QtCore/QMutex>
#include <QtCore/QThread>
#include <QtCore/QStringList>
#include <QJsonObject>
#include <QJsonValue>
#include <QtGui/QOpenGLContext>
#include <QtGui/QOffscreenSurface>
#include <QtGui/QSurfaceFormat>
#include "SpoutReceiver/SpoutReceiver.h"
// 使用 SpoutLibrary API 而不是 SpoutReceiver
#include "SpoutLibrary.h"

// 现在安全地包含 OpenCV
#include <opencv2/opencv.hpp>

#include "SpoutInInterface.hpp"
#include <memory>
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/ImageGpuUpload.h"
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include "TimestampGenerator/TimestampGenerator.hpp"
#include <QPointer>
#include <QSignalBlocker>
#include <atomic>

using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;

namespace Nodes
{
    /**
     * @brief Spout输入节点数据模型
     * 
     * 提供Spout图像接收功能，支持多发送器选择和实时图像传输
     */
    class SpoutInDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(QString source READ getSource WRITE setSource NOTIFY sourceChanged)
        Q_PROPERTY(bool enable READ getEnable WRITE setEnable NOTIFY enableChanged)

    public:
        /**
         * @brief 构造函数
         */
        SpoutInDataModel()
            : m_receiveThread(nullptr)
            , m_isReceiving(false)
        {
            InPortCount = 2;  // Spout输入不需要输入端口
            OutPortCount = 1;
            CaptionVisible = true;
            Caption = "Spout In";
            WidgetEmbeddable=false;
            Resizable = false;
            PortEditable = false;
            qRegisterMetaType<cv::Mat>("cv::Mat");
            qRegisterMetaType<NodeDataTypes::GpuTextureHandle>("NodeDataTypes::GpuTextureHandle");
            ensureImageDataBuffer(m_outputImageData, m_outputBuffer);
            initializeReceiver();
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "source";
                b.control=m_widget->m_senderComboBox;
                AbstractDelegateModel::registerExternalBinding("/source", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "enable";
                b.control=m_widget->m_startStopButton;
                AbstractDelegateModel::registerExternalBinding("/enable", this, b);
            }
        }

        /**
         * @brief 析构函数
         */
        ~SpoutInDataModel() override {
            m_shuttingDown.store(true);
            GlobalEventBus::instance()->unsubscribe(this);

            // 显式断开时钟订阅（getInstance 此时必然已存在；Qt 亦会随接收者析构自动断开）
            if (m_tickConnected) {
                disconnect(TimestampGenerator::getInstance(), nullptr, this, nullptr);
            }

            setEnable(false);

            if (m_receiveThread) {
                disconnect(m_receiveThread, nullptr, this, nullptr);
                m_receiveThread->stop();
                delete m_receiveThread;
                m_receiveThread = nullptr;
            }

            m_uploadScheduled.store(false);
            {
                QMutexLocker locker(&m_pendingMutex);
                m_pendingFrame = ImageFrame{};
            }
        }

        void afterModelReady() override {
            AbstractDelegateModel::afterModelReady();
            ImageGpuUpload::instance().warmup();
            auto bus = GlobalEventBus::instance();
            bus->subscribe(makeFullOscAddress("/source"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/enable"), this, SLOT(onGlobalEvent(GlobalEvent)));
            // 系统 tick 续推订阅（时钟线程发射 → 排队到本模型所在 GUI 线程）
            connect(TimestampGenerator::getInstance(),
                    &TimestampGenerator::frameCountUpdated,
                    this, &SpoutInDataModel::onSystemFrameTick,
                    Qt::QueuedConnection);
            m_tickConnected = true;
        }

        /**
         * @brief 获取端口数据类型
         * @param portType 端口类型
         * @param portIndex 端口索引
         * @return 数据类型
         */
        NodeDataType dataType(PortType portType, PortIndex portIndex) const override {
            Q_UNUSED(portIndex);
            switch (portType) {
            case PortType::Out:
                return ImageData().type();
            default:
                return VariableData().type();
            }
        }

        /**
         * @brief 获取输出数据
         * @param port 端口索引
         * @return 输出数据
         */
        std::shared_ptr<NodeData> outData(PortIndex const port) override {
            Q_UNUSED(port);
            return m_outputImageData ? m_outputImageData : std::make_shared<ImageData>();
        }

        /**
         * @brief 设置输入数据
         * @param data 输入数据
         * @param portIndex 端口索引
         */
        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override {
            switch (portIndex) {
                case 0: {
                    auto Data = std::dynamic_pointer_cast<VariableData>(data);
                    if (Data) {
                        setSource(Data->asString());
                    }
                }
                    break;
                case 1: {
                    auto Data = std::dynamic_pointer_cast<VariableData>(data);
                    if (Data)
                        setEnable(Data->asBool());

                }
                    break;
                default: {break;}
            }
            // Spout输入节点不接受输入数据
        }

        /**
         * @brief 保存节点状态
         * @return JSON对象
         */
        QJsonObject save() const override {
            QJsonObject modelJson;
            modelJson["currentSender"] = m_currentSender;
            modelJson["isReceiving"] = m_isReceiving;
            return modelJson;
        }

        /**
         * @brief 加载节点状态
         * @param jsonObject JSON对象
         */
        void load(QJsonObject const &jsonObject) override {
            if (jsonObject.contains("currentSender")) {
                setSource(jsonObject["currentSender"].toString());
            }
            if (jsonObject.contains("isReceiving") && jsonObject["isReceiving"].toBool()) {
                // 延迟启动，确保界面已初始化
                QTimer::singleShot(1000, [this]() {
                    setEnable(true);
                });
            }
        }
        
        /**
         * @brief 获取嵌入式控件
         * @return 控件指针
         */
        QWidget *embeddedWidget() override {
            if (!m_widget) {
                m_widget = new SpoutInInterface();
            }
            return m_widget;
        }

    public: // Getters and Setters
        QString getSource() const { return m_currentSender; }
        void setSource(const QString& value) {
            if (m_currentSender == value) return;

            m_currentSender = value;
            if (m_receiveThread) {
                // 线程内切换发送器（release 旧接收器 + SetReceiverName）；
                // 启停由 enable 属性独立控制，setSource 不改变启停状态
                m_receiveThread->setSenderName(value);
            }

            // Sync UI
            if (SpoutInInterface* widget = m_widget.data()) {
                QSignalBlocker blocker(widget->m_senderComboBox);
                widget->m_senderComboBox->setCurrentText(value);
            }

            emit sourceChanged(value);
        }

        bool getEnable() const { return m_isReceiving; }
        void setEnable(bool value) {
            if (m_isReceiving == value) return;
            
            if (value) {
                startReceiving();
            } else {
                stopReceiving();
            }
            // startReceiving/stopReceiving update m_isReceiving
            
            // Sync UI
            if (SpoutInInterface* widget = m_widget.data()) {
                QSignalBlocker blocker(widget->m_startStopButton);
                widget->m_startStopButton->setChecked(value);
            }

            emit enableChanged(value);
        }

    signals:
        void sourceChanged(const QString& source);
        void enableChanged(bool enabled);

    private Q_SLOTS:
        void onGlobalEvent(const GlobalEvent& ev) {
            if (ev.kind != GlobalEventKind::Command) return;
            QString localPath = ev.address.mid(ev.address.lastIndexOf("/") + 1);
            
            if (localPath == "source") {
                setSource(ev.payload.toString());
            } else if (localPath == "enable") {
                setEnable(ev.payload.toBool());
            }
        }

    public slots:
        /**
         * @brief 处理接收到的帧数据（CPU 兜底路径，BGRA）
         * @param frame 接收到的图像帧
         */
        void onFrameReceived(const cv::Mat& frame) {
            if (m_shuttingDown.load() || !m_isReceiving || frame.empty()) {
                return;
            }
            {
                QMutexLocker locker(&m_pendingMutex);
                ImageFrame pending;
                pending.image = frame; // 裸 CPU 帧（BGRA），GPU 上传留到 GUI 线程
                m_pendingFrame = std::move(pending);
            }
            scheduleUploadIfNeeded();
        }

        /**
         * @brief 处理接收到的纹理帧（GPU 直通路径，RAII 句柄浅共享）
         * @param handle 接收纹理句柄
         */
        void onFrameTextureReceived(const NodeDataTypes::GpuTextureHandle& handle) {
            if (m_shuttingDown.load() || !m_isReceiving || !handle.valid()) {
                return;
            }
            {
                QMutexLocker locker(&m_pendingMutex);
                ImageFrame pending;
                pending.texture = handle; // RAII 引用 +1，publish 前不会被回收
                m_pendingFrame = std::move(pending);
            }
            scheduleUploadIfNeeded();
        }

        /**
         * @brief 处理连接状态变化
         * @param connected 连接状态
         */
        void onConnectionStatusChanged(bool connected) {
            if (SpoutInInterface* widget = m_widget.data()) {
                widget->updateConnectionStatus(connected);
            }
        }
        
        /**
         * @brief 开始接收Spout数据
         */
        void startReceiving() {
            if (m_receiveThread && !m_isReceiving) {
                m_receiveThread->start(m_currentSender);
                m_isReceiving = true;
                emit onConnectionStatusChanged(true); // 通知 UI
            }
        }
        
        /**
         * @brief 停止接收Spout数据
         */
        void stopReceiving() {
            if (m_receiveThread && m_isReceiving) {
                m_receiveThread->stop();
                m_isReceiving = false;
                emit onConnectionStatusChanged(false);
            }

            m_uploadScheduled.store(false);
            {
                QMutexLocker locker(&m_pendingMutex);
                m_pendingFrame = ImageFrame{};
            }
            m_lastPublished = ImageFrame{}; // 续推留底一并清掉，重启后以新帧为准
            if (m_outputBuffer) {
                m_outputBuffer->clear();
            }
            m_lastPushedTimestamp = -1;
        }
        
        /**
         * @brief 选择发送器
         * @param senderName 发送器名称
         */
        void selectSender(const QString& senderName) {
            setSource(senderName);
        }
        
        /**
         * @brief 刷新发送器列表
         */
        void refreshSenders() {
            QStringList senders = SpoutReceiver::getSenderList();
            if (SpoutInInterface* widget = m_widget.data()) {
                widget->updateSenderList(senders);
            }
        }

        /** GUI 线程：Spout 帧 → GPU 纹理（或直通纹理浅共享）→ 输出 ring buffer */
        void publishPendingFrame()
        {
            m_uploadScheduled.store(false);

            if (m_shuttingDown.load() || !m_isReceiving) {
                return;
            }

            ImageFrame pending;
            {
                QMutexLocker locker(&m_pendingMutex);
                pending = m_pendingFrame; // 浅拷贝（纹理句柄引用+1 / Mat 引用计数），不清空：
                                          // onSystemFrameTick 每 tick 续推同一帧要用
            }

            if (!m_outputBuffer || pending.empty()) {
                return;
            }

            ensureImageDataBuffer(m_outputImageData, m_outputBuffer);
            const qint64 timestamp = mediaOutputTimestamp(
                TimestampGenerator::getInstance()->getCurrentFrameCount());

            ImageFrame out;
            if (pending.texture.valid()) {
                // GPU 直通帧：纹理句柄浅共享（RAII 引用计数），零像素拷贝
                out = ImageFrame::fromTexture(pending.texture, timestamp);
            } else if (!pending.image.empty()) {
                // CPU 兜底帧：BGRA8 快路径上传（worker 已直出 BGRA，跳过 BGR 转换）
                out = ImageFrame::fromBgra8Mat(std::move(pending.image), timestamp);
            }
            if (!out.texture.valid()) {
                qWarning() << "Spout In: GPU upload failed";
                return;
            }

            ImageFrame stored = out; // 先留底再移交（dedup push 走右值重载会吃掉帧）
            pushFrameToImageBufferDedup(m_outputBuffer, std::move(out), m_lastPushedTimestamp);
            m_lastPublished = std::move(stored);
        }

        /**
         * @brief 系统 tick 续推：对齐 Live ingest「每拍恒出帧」的显示契约
         *
         * Spout 发送端帧率与系统 tick 相位异步，仅按 IsFrameNew 事件发布时
         * ring buffer 的 timestamp 序列存在空洞，下游 getFrameByTimestamp
         * （纯精确匹配）在无发布 tick 上 miss。此处每 tick 用最近发布帧
         * （纹理句柄浅共享，零像素拷贝）以新系统戳续推，使每个 tick 都有帧
         * 可精确命中；与事件发布路径同 tick 撞戳时由 dedup 去重。
         */
        void onSystemFrameTick(qint64 frameCount)
        {
            if (m_shuttingDown.load() || !m_isReceiving || !m_outputBuffer) {
                return;
            }
            if (!m_lastPublished.texture.valid()) {
                return; // 从未成功发布过（GPU 上传失败/未连上），无可续推
            }
            const qint64 timestamp = mediaOutputTimestamp(frameCount);
            ImageFrame out = ImageFrame::fromTexture(m_lastPublished.texture, timestamp);
            pushFrameToImageBufferDedup(m_outputBuffer, std::move(out), m_lastPushedTimestamp);
        }

        /**
         * @brief 初始化接收器
         */
        void initializeReceiver() {
            m_receiveThread = new SpoutReceiver(this);
            connect(m_receiveThread, &SpoutReceiver::frameReceived,
                    this, &SpoutInDataModel::onFrameReceived, Qt::QueuedConnection);
            connect(m_receiveThread, &SpoutReceiver::frameTextureReceived,
                    this, &SpoutInDataModel::onFrameTextureReceived, Qt::QueuedConnection);
            connect(m_receiveThread, &SpoutReceiver::connectionStatusChanged,
                    this, &SpoutInDataModel::onConnectionStatusChanged, Qt::QueuedConnection);

            connect(m_widget, &SpoutInInterface::startReceiving, this, [this](){ setEnable(true); });
            connect(m_widget, &SpoutInInterface::stopReceiving, this, [this](){ setEnable(false); });
            connect(m_widget, &SpoutInInterface::senderSelected, this, &SpoutInDataModel::setSource);
            connect(m_widget, &SpoutInInterface::refreshRequested, this, &SpoutInDataModel::refreshSenders);
        }

        void scheduleUploadIfNeeded()
        {
            if (m_shuttingDown.load() || !m_isReceiving) {
                return;
            }
            if (!m_uploadScheduled.exchange(true)) {
                QMetaObject::invokeMethod(this, "publishPendingFrame", Qt::QueuedConnection);
            }
        }

    private:
        QPointer<SpoutInInterface> m_widget = new SpoutInInterface();

        SpoutReceiver* m_receiveThread = nullptr;

        std::shared_ptr<ImageData> m_outputImageData;
        std::shared_ptr<ImageTimestampRingQueue> m_outputBuffer;
        qint64 m_lastPushedTimestamp = -1;
        ImageFrame m_lastPublished;     ///< 最近成功发布帧（GUI 线程私有）：tick 续推数据源（texture 必有效）
        bool m_tickConnected = false;   ///< 系统 tick 订阅标志（析构时安全断开用）

        QMutex m_pendingMutex;
        ImageFrame m_pendingFrame;      ///< 待发布帧：texture 有效=GPU 直通，否则 image=CPU 兜底（BGRA）
        std::atomic<bool> m_uploadScheduled{false};
        std::atomic<bool> m_shuttingDown{false};

        QString m_currentSender;
        bool m_isReceiving = false;
    };
}
