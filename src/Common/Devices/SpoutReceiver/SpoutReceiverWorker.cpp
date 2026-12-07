//
// Created by WuBin on 2025/12/19.
//

#include "SpoutReceiverWorker.h"

#include <QtGui/QOffscreenSurface>
#include <QtGui/QSurfaceFormat>

namespace
{
/** 保底开关：设置 FLOW_SPOUTIN_FORCE_CPU=1 强制走 ReceiveImage CPU 路径（诊断对照用） */
const bool kSpoutInForceCpu = qEnvironmentVariableIsSet("FLOW_SPOUTIN_FORCE_CPU");
} // namespace

SpoutReceiverWorker::SpoutReceiverWorker(QObject* parent)
    : QThread(parent)
    , m_running(false)
    , m_switchRequested(false)
    , m_isConnected(false)
    , m_context(nullptr)
    , m_surface(nullptr)
    , m_spout(nullptr)
    , m_imageBuffer(nullptr)
    , m_width(0)
    , m_height(0)
{
    // 在创建线程（主线程）中初始化 Surface。
    // format 必须对齐共享组主 context（globalShareContext）的 profile/版本：
    // 强制 CompatibilityProfile 而主组是 Core 时 wglShareLists 静默失败，
    // 跨组 bind 共享纹理无效 → ReceiveTexture 拷出全黑（与 SpoutOut 同款教训）。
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

SpoutReceiverWorker::~SpoutReceiverWorker()
{
    stop();
    wait(3000);

    // Surface 必须在创建它的线程（通常是主线程）销毁
    if (m_surface) {
        m_surface->destroy();
        delete m_surface;
        m_surface = nullptr;
    }
}

void SpoutReceiverWorker::setSenderName(const QString& name)
{
    QMutexLocker locker(&m_mutex);
    if (m_senderName != name || m_pendingSenderName != name) {
        m_pendingSenderName = name;
        m_switchRequested = true;
    }
}

void SpoutReceiverWorker::stop()
{
    QMutexLocker locker(&m_mutex);
    m_running = false;
    m_switchRequested = true;
}

void SpoutReceiverWorker::run()
{
    // 1. 创建 OpenGL 上下文（在工作线程中），显式加入全局共享组：
    //    GPU 直通要把 Spout 共享纹理拷到本组纹理，不在共享组 = 黑帧
    m_context = new QOpenGLContext();
    if (QOpenGLContext* share = QOpenGLContext::globalShareContext()) {
        m_context->setShareContext(share);
    }
    m_context->setFormat(m_surface->format());
    if (!m_context->create()) {
        qWarning() << "SpoutReceiverWorker: Failed to create OpenGL context";
        return;
    }
    if (!m_context->shareContext()) {
        qWarning() << "SpoutReceiverWorker: WARNING - context not shared, GPU path unavailable";
    }
    qDebug() << "[SpoutIn] receiverCtx=" << m_context
             << "shareCtx=" << m_context->shareContext()
             << "ver=" << m_context->format().majorVersion() << "." << m_context->format().minorVersion()
             << "profile=" << static_cast<int>(m_context->format().profile())
             << "forceCpu=" << kSpoutInForceCpu;

    if (!m_context->makeCurrent(m_surface)) {
        qWarning() << "SpoutReceiverWorker: Failed to make OpenGL context current";
        delete m_context;
        m_context = nullptr;
        return;
    }

    // 2. 初始化 Spout
    initializeSpout();

    m_running = true;
    m_isConnected = false;
    // 3. 主循环
    while (true) {
        // 检查退出条件
        {
            QMutexLocker locker(&m_mutex);
            if (!m_running) {
                break;
            }
        }
        // 处理发送器切换
        bool switchNeeded = false;
        QString newSenderName;
        {
            QMutexLocker locker(&m_mutex);
            if (m_switchRequested) {
                switchNeeded = true;
                newSenderName = m_pendingSenderName;
                m_switchRequested = false;
            }
        }

        if (switchNeeded) {
            // 释放旧资源
            if (m_spout) {
                m_spout->ReleaseReceiver();
            }
            if (m_imageBuffer) {
                delete[] m_imageBuffer;
                m_imageBuffer = nullptr;
            }
            m_width = 0;
            m_height = 0;
            // 更新名称
            m_senderName = newSenderName;
            // 如果新名称不为空，尝试设置接收器名称
            if (!m_senderName.isEmpty() && m_spout) {
                m_spout->SetReceiverName(m_senderName.toLocal8Bit().data());
            }

            // 重置连接状态
            m_isConnected = false;
            emit connectionStatusChanged(false);
        }
        // 接收帧
        bool hasFrame = false;
        if (!m_senderName.isEmpty()) {
            hasFrame = receiveFrame();
        }

        // 更新连接状态
        if (hasFrame != m_isConnected) {
            m_isConnected = hasFrame;
            emit connectionStatusChanged(m_isConnected);
        }

        // 如果未连接或无帧，适当休眠以降低 CPU 占用
        if (!hasFrame) {
            msleep(33); // 约 30fps 的检查频率
        } else {
            // 有帧时限速防死循环；ReceiveImage/ReceiveTexture 内部含同步，
            // 对实时性要求高的场景可调小
            msleep(10);
        }
    }
    // 4. 清理
    cleanup();

    if (m_context) {
        m_context->doneCurrent();
        delete m_context;
        m_context = nullptr;
    }
}

void SpoutReceiverWorker::initializeSpout()
{
    m_spout = GetSpout();
    if (!m_spout) {
        qWarning() << "SpoutReceiverWorker: Failed to create Spout instance";
    }
}

bool SpoutReceiverWorker::receiveFrame()
{
    if (!m_spout) return false;

    unsigned int senderWidth = 0;
    unsigned int senderHeight = 0;
    HANDLE dxShareHandle = nullptr;
    DWORD dwFormat = 0;

    // 1. 周期性检查 SenderInfo 以应对分辨率变化（成员计数器，多实例互不干扰）
    ++m_infoCounter;
    if (m_width == 0 || m_height == 0 || (m_infoCounter % 60 == 0)) {
        if (!m_spout->GetSenderInfo(m_senderName.toStdString().c_str(),
                                    senderWidth, senderHeight, dxShareHandle, dwFormat)
            || senderWidth == 0 || senderHeight == 0) {
            return false; // 找不到发送器 = 断开
        }
        if (m_width != senderWidth || m_height != senderHeight) {
            // 分辨率变化，重新分配缓冲区
            delete[] m_imageBuffer;
            m_imageBuffer = nullptr;
            m_width = senderWidth;
            m_height = senderHeight;
            m_imageBuffer = new unsigned char[m_width * m_height * 4]; // BGRA（CPU 兜底路径用）
        }
    }

    if (m_width == 0 || m_height == 0 || !m_imageBuffer) return false;

    // 2. GPU 直通（默认）：每帧新建接收纹理（与上游 GPU 链纹理生命周期模式一致，RAII 自动回收），
    //    Spout 内部把共享纹理 GPU 拷进来，全程无 CPU 像素路径。
    //    bInvert=true：共享纹理 v=0 为图像底行（Out 端 bInvert=false 原样发出），
    //    翻转后本地纹理 v=0 为图像顶行，与 ImageFrame::fromMat 上传语义一致（下游采样惯例）。
    //    注意 Spout 的 ReceiveTexture 内部失败也恒返回 true，必须以 glGetError 为准。
    if (!kSpoutInForceCpu) {
        GLuint texId = 0;
        glGenTextures(1, &texId);
        if (texId != 0) {
            glBindTexture(GL_TEXTURE_2D, texId);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, m_width, m_height, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
            glBindTexture(GL_TEXTURE_2D, 0);

            while (glGetError() != GL_NO_ERROR) {} // 排空旧错误，保证下方检测的是本次调用
            const bool received = m_spout->ReceiveTexture(texId, GL_TEXTURE_2D, true);
            const GLenum glErr = glGetError();
            if (received && glErr == GL_NO_ERROR && m_spout->IsFrameNew()) {
                NodeDataTypes::GpuTextureHandle handle = NodeDataTypes::makeTextureLifetime(texId);
                handle.width = static_cast<int>(m_width);
                handle.height = static_cast<int>(m_height);
                handle.internalFormat = GL_RGBA8;
                emit frameTextureReceived(handle);
                return true;
            }
            if (glErr != GL_NO_ERROR) {
                qWarning() << "[SpoutIn] ReceiveTexture GL error 0x" << Qt::hex << glErr << Qt::dec
                           << "size=" << m_width << "x" << m_height << "-> 回落 CPU 路径";
            }
            // 未成功出帧：立即释放本次纹理（成功路径的回收由 RAII 句柄接管）
            glDeleteTextures(1, &texId);
        }
    }

    // 3. CPU 兜底：ReceiveImage → BGRA 直出（下游 fromBgra8Mat 快路径，跳过 BGR 转换）
    const bool result = m_spout->ReceiveImage(m_imageBuffer, GL_BGRA, false); // false = 不翻转
    if (result) {
        if (m_spout->IsFrameNew()) {
            cv::Mat bgraFrame(m_height, m_width, CV_8UC4, m_imageBuffer);
            emit frameReceived(bgraFrame.clone()); // 深拷贝（单缓冲会被下一轮覆写）
        }
        return true;
    }

    return false;
}

void SpoutReceiverWorker::cleanup()
{
    if (m_imageBuffer) {
        delete[] m_imageBuffer;
        m_imageBuffer = nullptr;
    }

    if (m_spout) {
        m_spout->ReleaseReceiver();
        m_spout->Release();
        m_spout = nullptr;
    }
}
