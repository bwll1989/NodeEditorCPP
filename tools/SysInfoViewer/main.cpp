//
// Created by Codex on 2026/12/15.
//
// MergeLink 系统信息独立工具（tools/SysInfoViewer → SysInfoViewer.exe）
//
// 【为什么独立成进程】
// hwinfo 的 GPU 后端会按需加载 NVML/CUDA/OpenCL/ADLX 等厂商库，采集过程
// 还涉及 WMI/SMBIOS 查询——放进 MergeLink 主进程存在与 OpenCV CUDA/OpenCL
// 的 ICD/上下文冲突风险，且可能唤醒独显、阻塞主线程。独立 exe 完全隔离，
// MergeLink 经 QProcess::startDetached 调起，生命周期互不影响。

#include <QApplication>
#include <QIcon>

#include "SystemInfoWidget.h"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    // 窗口图标：与 MergeLink 工具菜单一致（res/icons/property.png，经 qrc 内嵌）
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/property.png")));
    QApplication::setApplicationName(QStringLiteral("MergeLink SysInfoViewer"));
    QApplication::setOrganizationName(QStringLiteral("MergeLink"));
    SystemInfoWidget::showDialog(nullptr);
    return 0;
}