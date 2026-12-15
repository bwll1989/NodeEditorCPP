//
// Created by WuBin on 2025/12/25.
//

#ifndef SYSTEMINFOWIDGET_H
#define SYSTEMINFOWIDGET_H

#include <QDialog>
#include <QString>
#include <vector>

#include "Common/Devices/ResourceMonitor/HwinfoSystemSampler.hpp"

class SystemInfoWidget : public QDialog {
    Q_OBJECT
public:
    // 函数级注释：构造系统信息弹窗，初始化布局与控件
    explicit SystemInfoWidget(QWidget* parent = nullptr);
    // 函数级注释：静态便捷方法，创建并显示系统信息弹窗
    static void showDialog(QWidget* parent = nullptr);

private slots:
    // 函数级注释：导出系统信息到文件（.txt 人类可读 / .json 结构化）
    void onExportClicked();
private:
    // 函数级注释：采集 hwinfo 静态硬件信息快照（构造时一次性调用，避免每段重复 WMI 查询）
    void populate();
    // 函数级注释：把各段（标题,内容）收集到 sections_（populate 内调用；UI 与导出共用）
    void buildSections();
    // 函数级注释：获取操作系统信息（使用 Windows API RtlGetVersion）
    QString getOSInfo() const;
    // 函数级注释：获取CPU信息（使用 Windows Registry 和 GetLogicalProcessorInformation）
    QString getCPUInfo() const;
    // 函数级注释：获取内存信息（使用 Windows API GlobalMemoryStatusEx）
    QString getMemoryInfo() const;
    // 函数级注释：获取显卡信息（使用 Windows API EnumDisplayDevices，包括驱动版本）
    QString getGPUInfo() const;
    // 函数级注释：获取硬盘信息（使用 Windows API GetDiskFreeSpaceEx）
    QString getDiskInfo() const;
    // 函数级注释：获取网络信息（hwinfo 网卡列表 + Windows 网关）
    QString getNetworkInfo() const;
    // 函数级注释：获取主板信息（hwinfo：厂商/型号/BIOS 固件版本/日期）
    QString getMainboardInfo() const;
    // 函数级注释：获取电池信息（笔记本；无电池时提示）
    QString getBatteryInfo() const;
    // 函数级注释：获取显示器信息（分辨率/刷新率/DPI/缩放；Qt 多屏）
    QString getDisplayInfo() const;

    // 函数级注释：获取 OpenCV 的 GPU 能力信息（CUDA/OpenCL/UMat）
    QString getOpenCvInfo() const;
    // 函数级注释：获取系统可调用的 FFmpeg 可执行文件信息（路径与版本）
    QString getFfmpegInfo() const;

private:
    // hwinfo 静态硬件信息快照（populate() 填充；各 getter 优先取用，空字段回退 Win32）
    SystemStaticInfo staticInfo_{};
    // 各段（标题,内容）缓存：UI 渲染与导出共用同一数据源
    QVector<QPair<QString, QString>> sections_;
};

#endif //SYSTEMINFOWIDGET_H
