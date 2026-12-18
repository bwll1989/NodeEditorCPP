//
// Created by WuBin on 2025/12/19.
//

#include "SpoutReceiverWorker.h"

#include <QtGui/QOffscreenSurface>
#include <QtGui/QSurfaceFormat>
#include <QDateTime>

namespace
{
/** 保底开关：设置 FLOW_SPOUTIN_FORCE_CPU=1 强制走 ReceiveImage CPU 路径（诊断对照用）；
 *  用 int 值判断，"=0" 必须真的关闭（qEnvironmentVariableIsSet 只看存在性会误开） */
const bool kSpoutInForceCpu = qEnvironmentVariableIntValue("FLOW_SPOUTIN_FORCE_CPU") != 0;
} // namespace

SpoutReceiverWorker::SpoutReceiverWorker(QObject* parent)
    : QThread(parent)
    , m_running(false)
    , m_switchRequested(false)
    , m_isConnected(false)
    , m_context(nullptr)
    , m_surface(nullptr)
    , m_spout(nullptr)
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
    qDebug() << "SpoutIn: receiverCtx=" << m_context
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

    // 文件式诊断日志（闪屏排查；在 context 就绪后开启）
    diagOpen();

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
            m_cpuBufferPool.clear();
            m_width = 0;
            m_height = 0;
            // 更新名称
            m_senderName = newSenderName;
            // 如果新名称不为空，尝试设置接收器名称
            if (!m_senderName.isEmpty() && m_spout) {
                m_spout->SetReceiverName(m_senderName.toLocal8Bit().data());
            }

            // 换源给 GPU 直通一次重试机会：熔断计数只针对旧 sender 有意义，
            // 新 sender 的 interop/分辨率可能正常，否则会永久锁死在 CPU 兜底路径
            m_gpuFailStreak = 0;
            m_gpuDisabled = false;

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
            diagPrintf("%s sender=\"%s\"",
                       hasFrame ? "connected" : "disconnected",
                       m_senderName.toLocal8Bit().constData());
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
    diagClose();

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
            // 分辨率变化，丢弃旧尺寸的 CPU 缓冲池（下一拍按新尺寸惰性重建）
            m_cpuBufferPool.clear();
            m_width = senderWidth;
            m_height = senderHeight;
            // 释放接收器强制干净重建：interop 与 Spout 内部纹理尺寸缓存随重建刷新，
            // 下一拍 ReceiveTexture 置 IsUpdated（本函数对该拍跳过出帧）
            m_spout->ReleaseReceiver();
            // 尺寸变化通常伴随新的 interop，给 GPU 直通一次重试机会
            m_gpuFailStreak = 0;
            m_gpuDisabled = false;
        }
    }

    if (m_width == 0 || m_height == 0) return false;

    // 2. GPU 直通（默认）：持久 scratch 纹理接收 Spout 共享纹理拷贝，确认新帧后
    //    blit 到独立 RAII 输出纹理发布，全程无 CPU 像素路径。scratch/输出分离的原因：
    //      a) 输出纹理一经发布即被跨线程消费，不可被下一拍覆写（scratch 专职承拷）
    //      b) 无新帧的轮询拍零纹理分配（直发设计每拍分配/删除 8MB 纹理，100Hz churn）
    //      c) Spout 静默拷贝失败（共享纹理互斥锁超时，返回 true 但未拷贝）时 scratch
    //         仍是上一帧完整内容，blit 出合法旧帧而非未初始化垃圾帧（自愈，不闪黑）
    if (!kSpoutInForceCpu && !m_gpuDisabled) {
        if (!ensureScratchTexture()) {
            noteGpuFailure(QStringLiteral("scratch 纹理分配失败"));
            return true; // 连接状态不变，本拍不出帧
        }

        // bInvert=false：Out 端 bInvert=false 原样发出（实测定案，共享 DX 纹理自顶向下），
        // 接收不翻转 → 本地纹理 v=0 仍为图像顶行，与 CPU 兜底路径（ReceiveImage 不翻转 +
        // fromBgra8Mat 原样上传）同向，两路径帧可无损互换。
        // 注意 Spout 的 ReceiveTexture 内部失败也恒返回 true，必须以 glGetError 为准。
        while (glGetError() != GL_NO_ERROR) {} // 排空旧错误，保证下方检测的是本次调用
        const bool received = m_spout->ReceiveTexture(m_scratchTex, GL_TEXTURE_2D, false);
        const GLenum glErr = glGetError();
        if (!received) {
            return false; // 发送器断开（Spout 内部已释放接收器，下一拍自动重连）
        }
        if (glErr != GL_NO_ERROR) {
            noteGpuFailure(QStringLiteral("ReceiveTexture GL error 0x%1")
                               .arg(glErr, 4, 16, QLatin1Char('0')));
            diagPrintf("ReceiveTexture glErr=0x%04x", glErr);
            return true; // 拷贝失败 ≠ 断连：本拍不出帧，连接状态保持
        }
        if (m_spout->IsUpdated()) {
            // 连接/换源/重建 interop 的这一拍 Spout 提前返回、未拷贝，
            // scratch 仍是旧内容 → 禁发（直接发布会把重建期垃圾帧推给下游）
            ++m_dbgSkipFrames;
            diagPrintf("IsUpdated skip (rebuild frame) size=%ux%u newFrames=%lld",
                       m_width, m_height, m_dbgNewFrames);
            return true;
        }
        if (!m_spout->IsFrameNew()) {
            return true; // 无新帧：Spout 内部未拷贝，scratch 保持上一帧内容
        }

        // 新帧已拷入 scratch → blit 到独立输出纹理发布（不翻转，方向与 CPU 路径一致）
        ++m_dbgNewFrames;
        if (m_dbgNewFrames % 120 == 1) {
            // 心跳：发送端帧计数/FPS 对照，判读接收侧是否丢帧
            diagPrintf("hb newFrames=%lld senderFrame=%ld senderFps=%.1f size=%ux%u",
                       m_dbgNewFrames,
                       static_cast<long>(m_spout->GetSenderFrame()),
                       m_spout->GetSenderFps(),
                       m_width, m_height);
        }
        GLuint texId = 0;
        glGenTextures(1, &texId);
        if (texId != 0) {
            glBindTexture(GL_TEXTURE_2D, texId);
            setDefaultSampleParams();
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, m_width, m_height, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
            glBindTexture(GL_TEXTURE_2D, 0);

            if (m_spout->CopyTexture(m_scratchTex, GL_TEXTURE_2D, texId, GL_TEXTURE_2D,
                                     m_width, m_height, false, 0)
                && glGetError() == GL_NO_ERROR) {
                // 发布前同步：输出纹理将被跨线程/跨上下文消费（GUI 渲染端 bind），
                // 共享组无 fence 时消费端可能读到未完成的写入；旧 CPU 路径由
                // readback 隐式同步，此处 glFinish 等价兜底
                glFinish();
                NodeDataTypes::GpuTextureHandle handle = NodeDataTypes::makeTextureLifetime(texId);
                handle.width = static_cast<int>(m_width);
                handle.height = static_cast<int>(m_height);
                handle.internalFormat = GL_RGBA8;
                emit frameTextureReceived(handle);
                m_gpuFailStreak = 0;
                return true;
            }
            glDeleteTextures(1, &texId);
            noteGpuFailure(QStringLiteral("scratch→输出 blit 失败"));
            return true; // 本拍不出帧，连接状态保持
        }
        noteGpuFailure(QStringLiteral("输出纹理分配失败"));
        return true;
    }

    // 3. CPU 兜底：仅在强制开关或 GPU 熔断后逐帧执行。
    //    ReceiveImage → BGRA 直出（下游 fromBgra8Mat 快路径，跳过 BGR 转换）
    //
    //    frameReceived 走 QueuedConnection，Qt 对 cv::Mat 参数是浅拷贝（引用计数共享）。
    //    故不能用单缓冲轮转——GUI 未消费时下一帧覆写会造成跨线程竞争；clone() 虽安全但
    //    每帧 malloc 整张 BGRA。这里用引用计数缓冲池：只复用"仅池持有"(use_count==1)
    //    的缓冲，其余新建。emit 时 cv::Mat 按值传递自动 +1 引用，GUI 消费完自动归还。
    cv::Mat& bgra = acquireCpuBuffer();
    const bool result = m_spout->ReceiveImage(bgra.data, GL_BGRA, false); // false = 不翻转
    if (result) {
        if (m_spout->IsFrameNew()) {
            emit frameReceived(bgra); // 浅拷贝入队（引用+1），无需 clone
        }
        return true;
    }

    return false;
}

cv::Mat& SpoutReceiverWorker::acquireCpuBuffer()
{
    const cv::Size want(static_cast<int>(m_width), static_cast<int>(m_height));
    // 只复用"仅本池持有"(refcount==1)、且尺寸匹配的缓冲：下游 GUI 与 ring buffer
    // 都已释放引用，覆写安全。refcount 由 GUI 线程增减，这里用 CV_XADD 原子读，
    // 避免跨线程裸读的数据竞争（与 OpenCV 自身 addref/release 同一机制）。
    for (cv::Mat& buf : m_cpuBufferPool) {
        if (buf.size() == want && buf.type() == CV_8UC4 && buf.u
            && CV_XADD(&buf.u->refcount, 0) == 1) {
            return buf;
        }
    }
    // 无可复用缓冲：新建一块。稳态池大小 ≈ 下游 ring buffer 深度（被挤出的帧
    // 释放引用后其块回到 refcount==1、被本池复用），与 clone 方案常驻内存相当，
    // 但省掉每帧对整张 BGRA 的 malloc/free。
    m_cpuBufferPool.emplace_back(want, CV_8UC4);
    return m_cpuBufferPool.back();
}

void SpoutReceiverWorker::cleanup()
{
    // GPU 直通资源（context 仍 current，须在 doneCurrent 前释放）
    if (m_scratchTex != 0) {
        glDeleteTextures(1, &m_scratchTex);
        m_scratchTex = 0;
    }
    m_scratchWidth = 0;
    m_scratchHeight = 0;

    // CPU 缓冲池由 std::vector<cv::Mat> 按引用计数自动回收（下游持有的块待其消费完再释放）
    m_cpuBufferPool.clear();

    if (m_spout) {
        m_spout->ReleaseReceiver();
        m_spout->Release();
        m_spout = nullptr;
    }
}

bool SpoutReceiverWorker::ensureScratchTexture()
{
    if (m_scratchTex != 0 && m_scratchWidth == m_width && m_scratchHeight == m_height) {
        return true;
    }
    if (m_scratchTex != 0) {
        glDeleteTextures(1, &m_scratchTex);
        m_scratchTex = 0;
    }
    glGenTextures(1, &m_scratchTex);
    if (m_scratchTex == 0) {
        return false;
    }
    glBindTexture(GL_TEXTURE_2D, m_scratchTex);
    setDefaultSampleParams();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, m_width, m_height, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);
    m_scratchWidth = m_width;
    m_scratchHeight = m_height;
    return true;
}

void SpoutReceiverWorker::setDefaultSampleParams()
{
    // 采样契约与 ImageReadback 上传纹理一致（下游显示端不重设参数直接采样）：
    // 裸 glGenTextures 的缺省 MIN_FILTER=NEAREST_MIPMAP_LINEAR + NPOT 上 REPEAT
    // = 不完整纹理，采样结果驱动相关（黑/未定义）
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

void SpoutReceiverWorker::noteGpuFailure(const QString& reason)
{
    ++m_gpuFailStreak;
    if (m_gpuFailStreak == 1) {
        qWarning() << "SpoutIn: GPU passthrough failed:" << reason
                   << "size=" << m_width << "x" << m_height;
    }
    if (m_gpuFailStreak >= 30) {
        m_gpuDisabled = true;
        qWarning() << "SpoutIn: GPU passthrough failed" << m_gpuFailStreak
                   << "times in a row, circuit breaker to CPU path this session";
    }
}

// ── 文件式诊断日志（FLOW_SPOUTIN_DBG=<路径>；闪屏排查，低频事件）──

void SpoutReceiverWorker::diagOpen()
{
    const QString path = qEnvironmentVariable("FLOW_SPOUTIN_DBG");
    if (path.isEmpty()) {
        return;
    }
    m_dbgLog = fopen(path.toLocal8Bit().constData(), "a");
    if (m_dbgLog) {
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        fprintf(m_dbgLog, "==== SpoutIn diag open %lld ms ==== ctx=%p\n",
                nowMs, static_cast<void*>(m_context));
        fflush(m_dbgLog);
    }
}

void SpoutReceiverWorker::diagPrintf(const char* fmt, ...)
{
    if (!m_dbgLog) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    fprintf(m_dbgLog, "%lld ms ", QDateTime::currentMSecsSinceEpoch());
    vfprintf(m_dbgLog, fmt, args);
    va_end(args);
    fputc('\n', m_dbgLog);
    fflush(m_dbgLog);
}

void SpoutReceiverWorker::diagClose()
{
    if (m_dbgLog) {
        fprintf(m_dbgLog, "==== SpoutIn diag close：newFrames=%lld skip=%lld ====\n",
                m_dbgNewFrames, m_dbgSkipFrames);
        fclose(m_dbgLog);
        m_dbgLog = nullptr;
    }
}
