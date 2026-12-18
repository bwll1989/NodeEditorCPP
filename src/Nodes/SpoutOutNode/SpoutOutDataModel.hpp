#pragma once

// 防止 Windows 宏定义冲突
#ifndef NOMINMAX
#define NOMINMAX
#endif

// 防止 Windows.h 定义 min/max 宏
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include <QtCore/QObject>
#include <QtCore/QMutex>
#include <QtCore/QWaitCondition>
#include <QtCore/QThread>
#include <QtCore/QElapsedTimer>
#include <QJsonObject>
#include <QJsonValue>
#include <QtGui/QOpenGLContext>
#include <QtGui/QOffscreenSurface>
#include <QtGui/QSurfaceFormat>
#include <QDebug>
#include <cstdio>
#include <cstdarg>
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/ImageGpuUpload.h"
#include "Common/DataTypes/ImageReadback.h"
#include "TimestampGenerator/TimestampGenerator.hpp"
// 使用 SpoutLibrary API
#include "SpoutLibrary.h"

// 再次确保没有 min/max 宏定义
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// 现在安全地包含 OpenCV
#include <opencv2/opencv.hpp>

#include "SpoutOutInterface.hpp"
#include <QPointer>
#include <atomic>
#include <memory>

using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;

namespace
{
/** 保底开关：设置 FLOW_SPOUT_FORCE_CPU=1 强制走 SendImage CPU 路径（诊断对照用）；
 *  用 int 值判断，"=0" 必须真的关闭（qEnvironmentVariableIsSet 只看存在性会误开） */
const bool kSpoutForceCpu = qEnvironmentVariableIntValue("FLOW_SPOUT_FORCE_CPU") != 0;
} // namespace

namespace Nodes
{
namespace
{
/** SetSenderName 需要字节数组在调用期间保持有效 */
void setSpoutSenderName(SPOUTHANDLE spout, const QString& senderName)
{
    if (!spout) {
        return;
    }
    const QByteArray nameBytes = senderName.isEmpty()
                                     ? QByteArray("NodeEditor Spout")
                                     : senderName.toLocal8Bit();
    spout->SetSenderName(nameBytes.constData());
}

void destroyGlContextInWorkerThread(QOpenGLContext*& context)
{
    if (!context) {
        return;
    }
    context->doneCurrent();
    delete context;
    context = nullptr;
}

/** 统一转为 BGRA8（在发送线程调用，避免占用 GUI 线程） */
cv::Mat toBgraMat(const cv::Mat& src)
{
    if (src.empty()) {
        return {};
    }
    switch (src.channels()) {
    case 4:
        if (src.type() == CV_8UC4) {
            return src; // 已是 BGRA8，零拷贝
        }
        {
            cv::Mat out;
            src.convertTo(out, CV_8UC4);
            return out;
        }
    case 3: {
        cv::Mat out;
        cv::cvtColor(src, out, cv::COLOR_BGR2BGRA);
        return out;
    }
    case 1: {
        cv::Mat out;
        cv::cvtColor(src, out, cv::COLOR_GRAY2BGRA);
        return out;
    }
    default:
        return {};
    }
}
} // namespace

    /**
     * @brief Spout发送线程类
     * 
     * 在独立线程中处理Spout图像发送，避免阻塞主线程
     * 维护独立的 OpenGL 上下文以供 Spout 使用
     */
    class SpoutSenderThread : public QThread
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造函数
         * @param parent 父对象
         */
        explicit SpoutSenderThread(QObject* parent = nullptr)
            : QThread(parent)
            , m_spout(nullptr)
            , m_context(nullptr)
            , m_surface(nullptr)
            , m_nameChanged(false)
            , m_newFrameAvailable(false)
        {
            // 在主线程中创建 OffscreenSurface。
            // format 必须对齐共享组主 context（globalShareContext）的 profile/版本：
            // 强制 CompatibilityProfile 而主组是 Core 时 wglShareLists 静默失败，
            // 跨组 bind 上游纹理 ID 无效 → SendTexture 拷出全黑。
            QSurfaceFormat format = QSurfaceFormat::defaultFormat();
            if (QOpenGLContext* share = QOpenGLContext::globalShareContext()) {
                const QSurfaceFormat sf = share->format();
                format.setVersion(sf.majorVersion(), sf.minorVersion());
                format.setProfile(sf.profile());
            }

            m_surface = new QOffscreenSurface();
            m_surface->setFormat(format);
            m_surface->create();
        }

        /**
         * @brief 析构函数
         */
        ~SpoutSenderThread() override {
            stopSending();
            if (isRunning()) {
                wait(3000);
            }
            // m_surface 在主线程创建/销毁；m_context 仅在工作线程 run() 内创建/销毁
            if (m_surface) {
                m_surface->destroy();
                delete m_surface;
                m_surface = nullptr;
            }
        }

        /**
         * @brief 开始发送Spout数据
         */
        void startSending() {
            {
                QMutexLocker locker(&m_mutex);
                m_running.store(true, std::memory_order_release);
            }
            if (!isRunning()) {
                start();
            }
            m_frameCond.wakeAll();
        }

        /**
         * @brief 停止发送Spout数据
         */
        void stopSending() {
            {
                QMutexLocker locker(&m_mutex);
                m_running.store(false, std::memory_order_release);
            }
            m_frameCond.wakeAll();
        }

        /**
         * @brief 设置发送器名称
         * @param senderName 发送器名称
         */
        void setSenderName(const QString& senderName) {
            {
                QMutexLocker locker(&m_mutex);
                if (m_senderName != senderName) {
                    m_senderName = senderName;
                    m_nameChanged = true;
                }
            }
            m_frameCond.wakeAll();
        }

        /**
         * @brief 更新要发送的帧（整帧浅共享：GPU 纹理 RAII + Mat 引用计数，零像素拷贝；
         *        格式转换只在 CPU 兜底路径的发送线程做）
         * @param frame 输入环形缓冲的最新帧
         */
        void updateFrame(const ImageFrame& frame) {
            if (frame.empty()) return;

            {
                QMutexLocker locker(&m_mutex);
                m_nextFrame = frame; // 纹理 lifetime shared_ptr +1，Spout 用完前不会被上游删除
                m_newFrameAvailable = true;
            }
            m_frameCond.wakeAll();
        }

    signals:
        void connectionStatusChanged(bool sending);

    protected:
        /**
         * @brief 线程主循环
         *
         * 事件驱动：无新帧时休眠等待（不轮询），收到新帧才发送；
         * GPU 纹理直通（共享组纹理 SendTexture，零 CPU 像素路径），
         * 仅纯 CPU 帧才走 SendImage 兜底。静止画面不重复发送。
         */
        void run() override {
            m_context = new QOpenGLContext();
            // 显式加入全局共享组：直通路径要跨 context bind 上游纹理（SendTexture），
            // 不在共享组 = 纹理 ID 无效 = 黑帧。format 用 surface 实际生效格式（构造时已对齐主组）。
            if (QOpenGLContext* share = QOpenGLContext::globalShareContext()) {
                m_context->setShareContext(share);
            }
            m_context->setFormat(m_surface->format());
            if (!m_context->create()) {
                qDebug() << "SpoutSenderThread: Failed to create OpenGL context";
                delete m_context;
                m_context = nullptr;
                return;
            }
            if (!m_context->shareContext()) {
                qDebug() << "SpoutSenderThread: WARNING - context not shared, SendTexture path unavailable";
            }
            // 一次性诊断：share 组关系与格式（黑帧排查关键证据）
            qDebug() << "SpoutOut: senderCtx=" << m_context
                     << "shareCtx=" << m_context->shareContext()
                     << "globalShareCtx=" << QOpenGLContext::globalShareContext()
                     << "ver=" << m_context->format().majorVersion() << "." << m_context->format().minorVersion()
                     << "profile=" << static_cast<int>(m_context->format().profile())
                     << "forceCpu=" << kSpoutForceCpu;

            if (!m_context->makeCurrent(m_surface)) {
                qDebug() << "SpoutSenderThread: Failed to make OpenGL context current";
                destroyGlContextInWorkerThread(m_context);
                return;
            }

            m_spout = GetSpout();
            if (!m_spout) {
                qDebug() << "SpoutSenderThread: Failed to create Spout instance";
                destroyGlContextInWorkerThread(m_context);
                return;
            }

            // 文件式诊断日志（CPU 占用排查；context 就绪后开启）
            diagOpen();

            {
                QMutexLocker locker(&m_mutex);
                setSpoutSenderName(m_spout, m_senderName);
            }

            emit connectionStatusChanged(true);

            ImageFrame currentFrame;

            while (m_running.load(std::memory_order_acquire)) {
                bool hasNew = false;
                {
                    QMutexLocker locker(&m_mutex);
                    // 无新帧/无改名/未停止时深度休眠，直到 updateFrame/stop 唤醒
                    //（Qt 6 QWaitCondition 无谓词重载，手动循环防虚假唤醒）
                    while (m_newFrameAvailable != true
                           && m_nameChanged != true
                           && m_running.load(std::memory_order_acquire) == true) {
                        m_frameCond.wait(&m_mutex);
                    }
                    if (!m_running.load(std::memory_order_acquire)) {
                        break;
                    }

                    if (m_nameChanged) {
                        m_spout->ReleaseSender();
                        setSpoutSenderName(m_spout, m_senderName);
                        m_nameChanged = false;
                        qDebug() << "SpoutSenderThread: Sender name changed to" << m_senderName;
                    }

                    if (m_newFrameAvailable) {
                        std::swap(m_nextFrame, currentFrame); // 零拷贝交接（纹理 RAII 引用随行）
                        m_newFrameAvailable = false;
                        hasNew = true;
                    }
                }

                if (hasNew && !currentFrame.empty()) {
                    // SendTexture 内部失败也恒返回 true（WriteGLDXtexture 不回传错误），
                    // 必须以 glGetError 为准；报错即打日志（走 Flow 日志文件）
                    if (!kSpoutForceCpu && currentFrame.texture.valid()) {
                        // GPU 直通：共享组纹理可直接 bind（AA_ShareOpenGLContexts），
                        // Spout 内部拷到跨进程共享纹理，全程无 CPU 像素路径。
                        // bInvert=false：2026-12-07 实测与旧 CPU 链（readback flipY=true +
                        // SendImage false）方向一致；true 时上下颠倒。
                        while (glGetError() != GL_NO_ERROR) {} // 排空旧错误，保证下方检测的是本次调用
                        QElapsedTimer sendTimer;
                        sendTimer.start();
                        m_spout->SendTexture(
                            currentFrame.texture.textureId,
                            GL_TEXTURE_2D,
                            static_cast<unsigned int>(currentFrame.texture.width),
                            static_cast<unsigned int>(currentFrame.texture.height),
                            false);
                        const GLenum glErr = glGetError();
                        const double sendMs = static_cast<double>(sendTimer.nsecsElapsed()) / 1.0e6;
                        ++m_dbgFrames;
                        m_dbgSendMsTotal += sendMs;
                        m_dbgSendMsPeak = qMax(m_dbgSendMsPeak, sendMs);
                        if (glErr != GL_NO_ERROR) {
                            ++m_dbgErrors;
                            qDebug() << "SpoutOut: SendTexture GL error 0x" << Qt::hex << glErr << Qt::dec
                                     << "texId=" << currentFrame.texture.textureId
                                     << "size=" << currentFrame.texture.width << "x" << currentFrame.texture.height;
                            diagPrintf("SendTexture glErr=0x%04x texId=%u sendMs=%.3f",
                                       glErr, currentFrame.texture.textureId, sendMs);
                        }
                        if (m_dbgFrames % 120 == 1) {
                            // 心跳：窗口内平均/单帧峰值耗时 + 实际发送帧率（CPU 占用排查）
                            static thread_local QElapsedTimer hbWall;
                            if (m_dbgFrames == 1) {
                                hbWall.start();
                            }
                            const double wallS = qMax(1e-6, static_cast<double>(hbWall.restart()) / 1000.0);
                            diagPrintf("hb frames=%lld avgSendMs=%.3f peakSendMs=%.3f errors=%lld sendRate=%.1f/s",
                                       m_dbgFrames,
                                       m_dbgSendMsTotal / 120.0,
                                       m_dbgSendMsPeak,
                                       m_dbgErrors,
                                       120.0 / wallS);
                            m_dbgSendMsTotal = 0.0;
                            m_dbgSendMsPeak = 0.0;
                        }
                    } else {
                        // CPU 兜底：格式转换在发送线程，SendImage 上传。
                        // 纯纹理帧（无 CPU 缓存）必须传本线程已 makeCurrent 的 GL 函数表：
                        // 传 nullptr 会委托 ImageGpuUpload 单例，其 context 绑定在 GUI 线程，
                        // 工作线程 makeCurrent 会触发 Qt qFatal "Cannot make QOpenGLContext current in a different thread"。
                        // m_context 在 run() 内创建并 makeCurrent，且与上游纹理同处 globalShareContext 共享组，
                        // 读回可在本线程完成，不跨线程触碰 GUI context。
                        cv::Mat src = currentFrame.image;
                        if (src.empty() && currentFrame.texture.valid()) {
                            src = ImageReadback::matFromFrame(currentFrame, m_context->functions());
                        }
                        if (!src.empty()) {
                            cv::Mat bgra = toBgraMat(src);
                            if (!bgra.empty()) {
                                m_spout->SendImage(
                                    bgra.data,
                                    static_cast<unsigned int>(bgra.cols),
                                    static_cast<unsigned int>(bgra.rows),
                                    GL_BGRA,
                                    false);
                            }
                        }
                    }
                }
            }

            if (m_spout) {
                m_spout->ReleaseSender();
                m_spout->Release();
                m_spout = nullptr;
            }
            diagClose();

            emit connectionStatusChanged(false);
            destroyGlContextInWorkerThread(m_context);
        }

    private:
        std::atomic<bool> m_running{false};
        QMutex m_mutex;
        QWaitCondition m_frameCond;
        
        QString m_senderName;
        bool m_nameChanged;
        
        ImageFrame m_nextFrame;           ///< 最新待发帧（GPU 纹理优先，CPU 缓存兜底，整帧浅共享）
        bool m_newFrameAvailable;
        
        // SpoutLibrary 接口
        SPOUTHANDLE m_spout;
        
        // OpenGL 上下文
        QOpenGLContext* m_context;
        QOffscreenSurface* m_surface;

        // 文件式诊断日志（FLOW_SPOUTOUT_DBG=<路径>；CPU 占用排查，仅工作线程访问）
        FILE* m_dbgLog = nullptr;          ///< null = 未开启
        long long m_dbgFrames = 0;         ///< SendTexture 调用次数
        long long m_dbgErrors = 0;         ///< SendTexture GL 错误次数
        double m_dbgSendMsTotal = 0.0;     ///< SendTexture 累计耗时（心跳窗口内）
        double m_dbgSendMsPeak = 0.0;      ///< SendTexture 单帧峰值（心跳窗口内）

        void diagOpen() {
            const QString path = qEnvironmentVariable("FLOW_SPOUTOUT_DBG");
            if (path.isEmpty()) return;
            m_dbgLog = fopen(path.toLocal8Bit().constData(), "a");
            if (m_dbgLog) {
                fprintf(m_dbgLog, "==== SpoutOut diag open %lld ms name=\"%s\" ====\n",
                        static_cast<long long>(QDateTime::currentMSecsSinceEpoch()),
                        m_senderName.toLocal8Bit().constData());
                fflush(m_dbgLog);
            }
        }
        void diagPrintf(const char* fmt, ...) {
            if (!m_dbgLog) return;
            va_list args;
            va_start(args, fmt);
            fprintf(m_dbgLog, "%lld ms ", static_cast<long long>(QDateTime::currentMSecsSinceEpoch()));
            vfprintf(m_dbgLog, fmt, args);
            va_end(args);
            fputc('\n', m_dbgLog);
            fflush(m_dbgLog);
        }
        void diagClose() {
            if (m_dbgLog) {
                fprintf(m_dbgLog, "==== SpoutOut diag close：frames=%lld errors=%lld ====\n",
                        m_dbgFrames, m_dbgErrors);
                fclose(m_dbgLog);
                m_dbgLog = nullptr;
            }
        }
    };

    /**
     * @brief Spout输出节点数据模型
     * 
     * 将输入的图像数据通过 Spout 发送给其他应用程序
     */
    class SpoutOutDataModel : public AbstractDelegateModel
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造函数
         */
        SpoutOutDataModel()
            : m_widget(nullptr)
            , m_sendThread(nullptr)
            , m_isSending(false)
        {
            InPortCount = 2;
            OutPortCount = 0;
            CaptionVisible = true;
            Caption = "Spout Out";
            Resizable = false;
            PortEditable = false;
            
            initializeSender();
        }

        /**
         * @brief 析构函数
         */
        ~SpoutOutDataModel() override {
            m_shuttingDown.store(true);

            disconnect(TimestampGenerator::getInstance(), nullptr, this, nullptr);

            if (m_isSending) {
                m_isSending = false;
                if (m_sendThread) {
                    m_sendThread->stopSending();
                }
            }

            if (m_sendThread) {
                disconnect(m_sendThread, nullptr, this, nullptr);
                if (m_sendThread->isRunning()) {
                    m_sendThread->wait(3000);
                }
                delete m_sendThread;
                m_sendThread = nullptr;
            }

            m_inImage0.reset();
        }

        void afterModelReady() override {
            AbstractDelegateModel::afterModelReady();
            ImageGpuUpload::instance().warmup();

            connect(TimestampGenerator::getInstance(),
                    &TimestampGenerator::frameCountUpdated,
                    this,
                    [this](qint64) { trySendLatestFrame(); },
                    Qt::QueuedConnection);
        }

        /**
         * @brief 获取端口数据类型
         */
        NodeDataType dataType(PortType portType, PortIndex portIndex) const override {
            Q_UNUSED(portIndex);
            switch (portType) {
            case PortType::In:
                if (portIndex==0)
                    return ImageData().type();
                else
                    return VariableData().type();
            default:
                return VariableData().type();
            }
        }

        /**
         * @brief 获取输出数据 (无输出)
         */
        std::shared_ptr<NodeData> outData(PortIndex const port) override {
            Q_UNUSED(port);
            return nullptr;
        }

        QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
        {

            switch (portType) {
                case QtNodes::PortType::In:
                    switch (portIndex)
                    {
                    case 0:
                            return "IMAGE";
                    case 1:
                            return "ENABLE";
                    }
                case QtNodes::PortType::Out:
                    return "";
                default:
                    break;
            }
            return "";
        }
        /**
         * @brief 设置输入数据
         */
        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override {
            switch (portIndex) {
            case 0: {
                m_inImage0 = std::dynamic_pointer_cast<ImageData>(data);
                m_lastSeenInputTimestamp = -1;
                return;
            }
            case 1: {
                bool enabled = false;
                if (data) {
                    auto variableData = std::dynamic_pointer_cast<VariableData>(data);
                    if (variableData) {
                        enabled = variableData->asBool();
                    }
                }
                setSendingEnabled(enabled);
                return;
            }
            default:
                return;
            }
        }

        /**
         * @brief 创建嵌入式控件
         */
        QWidget* embeddedWidget() override {
            if (!m_widget) {
                m_widget = new SpoutOutInterface();

                connect(m_widget, &SpoutOutInterface::startSending,
                        this, &SpoutOutDataModel::onStartSending);
                connect(m_widget, &SpoutOutInterface::stopSending,
                        this, &SpoutOutDataModel::onStopSending);
                connect(m_widget, &SpoutOutInterface::senderNameChanged,
                        this, &SpoutOutDataModel::onSenderNameChanged);
            }
            return m_widget.data();
        }

        /**
         * @brief 保存节点状态
         */
        QJsonObject save() const override {
            QJsonObject modelJson;
            modelJson["senderName"] = m_senderName;
            modelJson["isSending"] = m_isSending;
            return modelJson;
        }

        /**
         * @brief 加载节点状态
         */
        void load(QJsonObject const& p) override {
            QJsonValue v = p["senderName"];
            if (!v.isUndefined()) {
                m_senderName = v.toString();
                if (m_sendThread) {
                    m_sendThread->setSenderName(m_senderName);
                }
            }
            v = p["isSending"];
            if (!v.isUndefined()) {
                setSendingEnabled(v.toBool());
            }
        }

    private slots:
        void onStartSending() {
            setSendingEnabled(true);
        }

        void onStopSending() {
            setSendingEnabled(false);
        }

        void onSenderNameChanged(const QString& name) {
            m_senderName = name;
            if (m_sendThread) {
                m_sendThread->setSenderName(name);
            }
        }

    private:
        /**
         * @brief 设置发送启停状态（UI/端口统一入口）
         * @param enabled true 开始发送，false 停止发送
         */
        void setSendingEnabled(bool enabled) {
            if (m_shuttingDown.load()) {
                return;
            }

            if (m_isSending == enabled) {
                if (SpoutOutInterface* widget = m_widget.data()) {
                    widget->updateConnectionStatus(m_isSending);
                }
                return;
            }

            m_isSending = enabled;
            if (m_sendThread) {
                if (enabled) {
                    m_lastSeenInputTimestamp = -1;
                    m_sendThread->startSending();
                    trySendLatestFrame();
                } else {
                    m_sendThread->stopSending();
                }
            }
            if (SpoutOutInterface* widget = m_widget.data()) {
                widget->updateConnectionStatus(enabled);
            }
        }

        /** 系统 tick：有新输入帧且正在发送时，整帧浅共享交给 Spout 发送线程（GPU 纹理直通） */
        void trySendLatestFrame()
        {
            if (m_shuttingDown.load() || !m_isSending || !m_sendThread || !m_inImage0
                || imageDataIsEmpty(m_inImage0)) {
                return;
            }

            ImageFrame peek;
            if (!getLatestImageFrame(m_inImage0, peek) || peek.empty()) {
                return;
            }
            if (peek.timestamp >= 0 && peek.timestamp <= m_lastSeenInputTimestamp) {
                return;
            }

            m_lastSeenInputTimestamp = peek.timestamp;
            m_sendThread->updateFrame(peek); // 整帧浅共享：纹理 RAII + Mat 引用计数，零像素拷贝
        }

        void initializeSender() {
            m_sendThread = new SpoutSenderThread(this);

            m_senderName = "NodeEditor Spout";
            m_sendThread->setSenderName(m_senderName);
        }

        QPointer<SpoutOutInterface> m_widget;
        SpoutSenderThread* m_sendThread = nullptr;

        std::shared_ptr<ImageData> m_inImage0;
        qint64 m_lastSeenInputTimestamp = -1;

        bool m_isSending = false;
        QString m_senderName;
        std::atomic<bool> m_shuttingDown{false};
    };
}
