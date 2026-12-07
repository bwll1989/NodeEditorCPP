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
 * 接收路径（2026-12-07）：
 *   - GPU 直通（默认）：ReceiveTexture 到每帧新建的共享组纹理，RAII 句柄出帧，
 *     全程无 CPU 像素路径（与 SpoutOut 的 SendTexture 对称）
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
    unsigned char* m_imageBuffer; // CPU 兜底路径的接收缓冲
    unsigned int m_width;
    unsigned int m_height;
};
