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

#include <QThread>
#include <QMutex>
#include <QOpenGLContext>
#include <QOffscreenSurface>
#include <QSize>
#include <QDebug>

#include <cstdio>
#include <vector>

#include "SpoutLibrary.h"

// 再次确保没有 min/max 宏定义
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include <opencv2/opencv.hpp>

#include "Common/DataTypes/GpuTextureHandle.h"

/**
 * @brief Spout接收器工作线程
 *
 * 负责在独立线程中管理 OpenGL 上下文和 Spout 接收操作。
 * 实现了线程安全的发送器切换和图像接收。
 *
 * 接收路径（2026-12-07 闪屏修复版）：
 *   - GPU 直通（默认）：持久 scratch 纹理接收 Spout 拷贝，确认新帧后 blit 到
 *     独立 RAII 输出纹理发布，全程无 CPU 像素路径（与 SpoutOut 的 SendTexture 对称）。
 *     scratch/输出分离 + IsUpdated 跳过重建拍 + bInvert=false 与 CPU 路径同向 +
 *     glFinish 发布前同步；GPU 连续失败熔断本会话转 CPU，杜绝两路径混发
 *   - CPU 兜底：ReceiveImage BGRA 直出（下游走 fromBgra8Mat 快路径），
 *     环境变量 FLOW_SPOUTIN_FORCE_CPU=1 可强制
 */
class SpoutReceiverWorker : public QThread
{
    Q_OBJECT

public:
    explicit SpoutReceiverWorker(QObject* parent = nullptr);
    ~SpoutReceiverWorker() override;

    /**
     * @brief 设置目标发送器名称
     * @param name 发送器名称
     */
    void setSenderName(const QString& name);

    /**
     * @brief 停止接收并退出线程
     */
    void stop();

signals:
    /**
     * @brief 收到新帧信号（CPU 兜底路径）
     * @param frame OpenCV 格式的图像（BGRA）
     */
    void frameReceived(cv::Mat frame);

    /**
     * @brief 收到新帧信号（GPU 直通路径）
     * @param frame 接收纹理句柄（RAII；接收线程创建，进程内共享组可用）
     */
    void frameTextureReceived(const NodeDataTypes::GpuTextureHandle& frame);

    /**
     * @brief 连接状态改变信号
     * @param connected 是否已连接到发送器
     */
    void connectionStatusChanged(bool connected);

protected:
    /**
     * @brief 线程主循环
     */
    void run() override;

private:
    /**
     * @brief 初始化 Spout 实例
     */
    void initializeSpout();

    /**
     * @brief 接收单帧图像（GPU 直通优先，CPU 兜底）
     * @return 是否成功接收（连接有效）
     */
    bool receiveFrame();

    /** @brief 确保持久 scratch 接收纹理就绪（尺寸跟随 sender；参数与 ImageReadback 契约一致） */
    bool ensureScratchTexture();

    /** @brief 设置下游显示契约的采样参数（GL_LINEAR + CLAMP_TO_EDGE；缺省值构成不完整纹理） */
    static void setDefaultSampleParams();

    /** @brief GPU 路径失败记账：一次性告警，连续 30 次熔断本会话 GPU 直通（防与 CPU 路径混发） */
    void noteGpuFailure(const QString& reason);

    /**
     * @brief 取一块可复用的 CPU 接收缓冲（仅 CPU 兜底路径）
     *
     * QueuedConnection 对 cv::Mat 是浅拷贝（引用计数共享），因此不能简单双缓冲轮转
     * ——下游 GUI 未消费时下一帧覆写会造成数据竞争。这里只复用引用计数为 1
     * （仅本池持有、下游已全部释放）的缓冲；否则新建。稳态零分配，池大小随下游
     * ring buffer 深度收敛（被挤出的帧释放引用后其块自动回到可复用状态）。
     */
    cv::Mat& acquireCpuBuffer();

    /**
     * @brief 文件式诊断日志（闪屏排查用）
     *
     * 环境变量 FLOW_SPOUTIN_DBG=<文件路径> 开启；stderr 随后台 shell 退出即丢，
     * 故走文件。仅记录低频事件（连接切换/重建跳帧/GL 错误/每 120 新帧心跳）。
     */
    void diagOpen();
    void diagPrintf(const char* fmt, ...);
    void diagClose();

    /**
     * @brief 清理资源
     */
    void cleanup();

    // 线程同步
    QMutex m_mutex;
    bool m_running;

    // 发送器名称管理
    QString m_senderName;         // 当前工作线程使用的名称
    QString m_pendingSenderName;  // 待切换的名称
    bool m_switchRequested;       // 切换请求标志

    // 状态
    bool m_isConnected;
    int m_infoCounter = 0;        // GetSenderInfo 周期检查计数（成员而非 static：多实例不共享）

    // OpenGL 资源
    QOpenGLContext* m_context;
    QOffscreenSurface* m_surface;

    // Spout 资源
    SPOUTHANDLE m_spout;
    unsigned int m_width;
    unsigned int m_height;

    // CPU 兜底接收缓冲池（引用计数复用，消除每帧 clone 的 malloc；仅工作线程访问）
    std::vector<cv::Mat> m_cpuBufferPool;

    // GPU 直通状态（仅工作线程访问，无需加锁）
    GLuint m_scratchTex = 0;      ///< 持久接收 scratch 纹理（Spout 拷入；非新帧轮询拍零分配）
    unsigned int m_scratchWidth = 0;
    unsigned int m_scratchHeight = 0;
    int m_gpuFailStreak = 0;      ///< GPU 拷贝连续失败计数（≥30 熔断转 CPU）
    bool m_gpuDisabled = false;   ///< 本会话 GPU 直通熔断标志

    // 诊断日志（仅工作线程访问）
    FILE* m_dbgLog = nullptr;         ///< FLOW_SPOUTIN_DBG 指定的日志文件（null=未开启）
    long long m_dbgNewFrames = 0;     ///< 已接收新帧计数（心跳用）
    long long m_dbgSkipFrames = 0;    ///< IsUpdated/无新帧轮询拍计数（诊断节流）
};
