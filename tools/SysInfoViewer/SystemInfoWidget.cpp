//
// Created by WuBin on 2025/12/25.
//
#include "SystemInfoWidget.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QClipboard>
#include <QGroupBox>
#include <QPushButton>
#include <QSysInfo>
#include <QTimeZone>
#include <QDateTime>
#include <QFileDialog>
#include <QFile>
#include <QTextStream>
#include <QMessageBox>
#include <QVBoxLayout>
#include <QLabel>
#include <QProcess>
#include <QScrollArea>
#include <QCoreApplication>
#include <QFileInfo>
#include <QSettings>
#include <QGuiApplication>
#include <QScreen>
#include <QStandardPaths>

#include "Common/ProcessGuard/JobGuard.hpp"
#include <QHash>

#include <opencv2/core.hpp>
#include <opencv2/core/cuda.hpp>
#include <opencv2/core/ocl.hpp>
namespace {
// 函数级注释：毫秒 → "X 天 X 小时 X 分"（开机时长展示用）
QString formatUptimeMs(quint64 ms) {
    const qint64 totalSec = static_cast<qint64>(ms / 1000);
    const qint64 d = totalSec / 86400;
    const qint64 h = (totalSec % 86400) / 3600;
    const qint64 m = (totalSec % 3600) / 60;
    if (d > 0) return QCoreApplication::translate("SystemInfoWidget", "%1 天 %2 小时 %3 分").arg(d).arg(h).arg(m);
    if (h > 0) return QCoreApplication::translate("SystemInfoWidget", "%1 小时 %2 分").arg(h).arg(m);
    return QCoreApplication::translate("SystemInfoWidget", "%1 分").arg(m);
}
}  // namespace
#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <iptypes.h>
#include <malloc.h>
#endif

// 函数级注释：构造系统信息弹窗：卡片式分组布局（标题行 + 逐段卡片 + 导出/复制）
SystemInfoWidget::SystemInfoWidget(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("系统信息"));
    setWindowIcon(QIcon(QStringLiteral(":/icons/property.png")));
    setMinimumWidth(680);
    resize(720, 720);

    // hwinfo 静态信息一次采集（WMI/SMBIOS 查询毫秒级）；段数据同步收集到
    // sections_，UI 渲染与导出功能共用同一数据源
    populate();

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(0);
    layout->setContentsMargins(0, 0, 0, 0);

    QScrollArea* scrollArea = new QScrollArea(this);
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    layout->addWidget(scrollArea);

    QWidget* container = new QWidget(scrollArea);
    scrollArea->setWidget(container);

    QVBoxLayout* root = new QVBoxLayout(container);
    root->setSpacing(10);
    root->setContentsMargins(20, 14, 20, 14);

    // ---- 头部：标题 + 采集时间 + 复制全部/导出按钮 ----
    {
        QHBoxLayout* header = new QHBoxLayout();
        header->setSpacing(12);

        auto* title = new QLabel(tr("系统信息"), container);
        QFont titleFont = title->font();
        titleFont.setPointSize(titleFont.pointSize() + 3);
        titleFont.setBold(true);
        title->setFont(titleFont);
        header->addWidget(title);

        auto* subtitle = new QLabel(
            tr("采集于 %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))),
            container);
        subtitle->setStyleSheet(QStringLiteral("color: palette(mid);"));
        header->addWidget(subtitle);
        header->addStretch();

        auto* copyAllBtn = new QPushButton(tr("复制全部"), container);
        copyAllBtn->setToolTip(tr("复制全部信息到剪贴板（纯文本，与导出 .txt 同格式）"));
        connect(copyAllBtn, &QPushButton::clicked, this, [this]() {
            QStringList text;
            text << tr("MergeLink 系统信息");
            for (const auto& [label, content] : sections_) {
                text << QStringLiteral("======== %1 ========").arg(label) << content << QString();
            }
            QGuiApplication::clipboard()->setText(text.join("\n"));
        });
        header->addWidget(copyAllBtn);

        auto* exportBtn = new QPushButton(tr("导出信息…"), container);
        exportBtn->setToolTip(tr("导出为 .txt（人类可读）或 .json（结构化）文件"));
        connect(exportBtn, &QPushButton::clicked, this, &SystemInfoWidget::onExportClicked);
        header->addWidget(exportBtn);

        root->addLayout(header);
    }

    // ---- 逐段卡片：QGroupBox 分组，内容可选中复制 ----
    for (int idx = 0; idx < sections_.size(); ++idx) {
        auto* card = new QGroupBox(sections_[idx].first, container);
        auto* cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(12, 4, 12, 8);
        cardLayout->setSpacing(4);

        auto* contentLabel = new QLabel(sections_[idx].second, card);
        contentLabel->setWordWrap(true);
        contentLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        cardLayout->addWidget(contentLabel);

        root->addWidget(card);
    }

    root->addStretch();
}
static inline QPoint centerOnScreen(QWidget* w) {
    if (QGuiApplication::primaryScreen()) {
        QRect r = QGuiApplication::primaryScreen()->geometry();
        QSize s = w->sizeHint();
        return QPoint(r.center().x() - s.width()/2, r.center().y() - s.height()/2);
    }
    return QPoint(100, 100);
}
void SystemInfoWidget::showDialog(QWidget* parent) {
    SystemInfoWidget dlg(parent);
    dlg.move(centerOnScreen(&dlg));
    dlg.exec();
}

// 函数级注释：采集 hwinfo 静态硬件信息快照 + 收集各段文本（UI 与导出共用）
void SystemInfoWidget::populate() {
    staticInfo_ = GetSystemStaticInfo();
    buildSections();
    // 预留：若后续采用异步采集，可在此集中更新UI
}

// 函数级注释：收集各段（标题,内容）到 sections_；导出功能直接复用
void SystemInfoWidget::buildSections() {
    sections_.clear();
    sections_.append({tr("系统"), getOSInfo()});
    sections_.append({tr("主板"), getMainboardInfo()});
    sections_.append({QStringLiteral("CPU"), getCPUInfo()});
    sections_.append({tr("内存"), getMemoryInfo()});
    sections_.append({tr("硬盘"), getDiskInfo()});
    sections_.append({tr("网络"), getNetworkInfo()});
    sections_.append({tr("显卡"), getGPUInfo()});
    sections_.append({tr("显示器"), getDisplayInfo()});
    sections_.append({tr("电池"), getBatteryInfo()});
    sections_.append({QStringLiteral("OpenCV"), getOpenCvInfo()});
    sections_.append({QStringLiteral("FFmpeg"), getFfmpegInfo()});
}

/**
 * 函数级注释：导出系统信息到文件。
 *   - .txt  ：UTF-8（带 BOM）人类可读文本，段标题 + 内容 + 分隔线；
 *   - .json ：{"application","exportedAt","sections":[{section,content}…]} 结构化。
 */
void SystemInfoWidget::onExportClicked() {
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString defaultDir = desktop.isEmpty() ? QCoreApplication::applicationDirPath() : desktop;

    const QString path = QFileDialog::getSaveFileName(
        this, tr("导出系统信息"),
        defaultDir + QStringLiteral("/系统信息_%1.txt").arg(stamp),
        tr("文本文件 (*.txt);;JSON 文件 (*.json)"));
    if (path.isEmpty()) {
        return;  // 用户取消
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, tr("导出失败"),
                             tr("无法写入文件：\n%1\n\n%2").arg(path, file.errorString()));
        return;
    }

    if (path.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
        QJsonArray sections;
        for (const auto& [label, content] : sections_) {
            QJsonObject entry;
            entry.insert(QStringLiteral("section"), label);
            entry.insert(QStringLiteral("content"), content);
            sections.append(entry);
        }
        QJsonObject root;
        root.insert(QStringLiteral("application"), QStringLiteral("MergeLink SysInfoViewer"));
        root.insert(QStringLiteral("exportedAt"), QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
        root.insert(QStringLiteral("sections"), sections);
        file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    } else {
        QTextStream stream(&file);
        stream.setEncoding(QStringConverter::Utf8);
        stream.setGenerateByteOrderMark(true);  // 记事本直接打开不乱码
        stream << tr("MergeLink 系统信息") << "\n"
               << tr("导出时间: %1").arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs)) << "\n\n";
        for (const auto& [label, content] : sections_) {
            stream << "======== " << label << " ========" << "\n" << content << "\n\n";
        }
        stream.flush();
    }
    file.close();

    QMessageBox::information(this, tr("导出成功"), tr("已导出到：\n%1").arg(path));
}
// 函数级注释：获取操作系统信息（使用 Registry 和 Windows API）
QString SystemInfoWidget::getOSInfo() const {
    // 首选：hwinfo 跨平台采集（名称/营销版本/Build/架构/内核/虚拟化）
    if (!staticInfo_.osName.empty()) {
        QStringList lines;
        QString first = QString::fromStdString(staticInfo_.osName);
        if (staticInfo_.osMarketingName) {
            first += " " + QString::fromStdString(*staticInfo_.osMarketingName);
        }
        const QString version = QString::fromStdString(staticInfo_.osVersion);
        if (!version.isEmpty()) {
            // version 形如 "10.0.22631" → 展示为 Build 22631
            first += QString(" (Build %1)").arg(version.section('.', -1));
        }
        first += " " + QString::fromStdString(staticInfo_.osArchitecture);
        if (staticInfo_.osBits) {
            first += tr("（%1 位）").arg(*staticInfo_.osBits);
        }
        lines << first;
        if (staticInfo_.osKernel) {
            lines << tr("内核: %1").arg(QString::fromStdString(*staticInfo_.osKernel));
        }
        if (staticInfo_.hypervisor) {
            lines << tr("运行环境: %1（检测到虚拟化层）").arg(QString::fromStdString(*staticInfo_.hypervisor));
        }
        // 主机身份 / 开机时长 / 时区
        lines << tr("计算机名: %1").arg(QSysInfo::machineHostName());
        const QString user = qEnvironmentVariable("USERNAME");
        if (!user.isEmpty()) {
            lines << tr("当前用户: %1").arg(user);
        }
#ifdef Q_OS_WIN
        lines << tr("开机时长: %1").arg(formatUptimeMs(GetTickCount64()));
#endif
        const QDateTime now = QDateTime::currentDateTime();
        lines << tr("时区: %1（UTC%2%3）")
                     .arg(QString::fromUtf8(QTimeZone::systemTimeZoneId()),
                          now.offsetFromUtc() >= 0 ? QStringLiteral("+") : QStringLiteral("-"),
                          QTime(0, 0).addSecs(qAbs(now.offsetFromUtc())).toString(QStringLiteral("hh:mm")));
        return lines.join("\n");
    }

    // 回退：Windows 注册表 + RtlGetVersion（hwinfo 未提供时）
#ifdef Q_OS_WIN
    QString productName = "Windows";
    QString displayVersion;
    QString buildNumber;

    // 从注册表获取产品名称和版本号
    QSettings reg(R"(HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion)", QSettings::NativeFormat);
    productName = reg.value("ProductName").toString();
    displayVersion = reg.value("DisplayVersion").toString();
    if (displayVersion.isEmpty()) {
        displayVersion = reg.value("ReleaseId").toString();
    }

    // 获取构建号
    typedef LONG (WINAPI *RtlGetVersionPtr)(PRTL_OSVERSIONINFOW);
    HMODULE hMod = GetModuleHandleW(L"ntdll.dll");
    if (hMod) {
        RtlGetVersionPtr fxPtr = (RtlGetVersionPtr)GetProcAddress(hMod, "RtlGetVersion");
        if (fxPtr != nullptr) {
            RTL_OSVERSIONINFOW rovi = { 0 };
            rovi.dwOSVersionInfoSize = sizeof(rovi);
            if (fxPtr(&rovi) == 0) {
                buildNumber = QString::number(rovi.dwBuildNumber);
            }
        }
    }

    // 获取系统架构
    QString arch = "x86";
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) {
        arch = "64-bit";
    } else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) {
        arch = "ARM64";
    }

    QString fullInfo = productName;
    if (!displayVersion.isEmpty()) {
        fullInfo += " " + displayVersion;
    }
    if (!buildNumber.isEmpty()) {
        fullInfo += QString(" (Build %1)").arg(buildNumber);
    }
    fullInfo += " " + arch;

    return fullInfo;
#else
    return tr("非Windows系统");
#endif
}
QString SystemInfoWidget::getCPUInfo() const {
    // 首选：hwinfo（型号/核线程/P-E核/缓存/频率/TDP/指令集）
    if (!staticInfo_.cpu.model.empty()) {
        const auto& cpu = staticInfo_.cpu;
        QStringList lines;
        QString first = QString::fromStdString(cpu.model);
        if (cpu.physicalCores > 0 && cpu.logicalCores > 0) {
            first += tr("，%1核/%2线程").arg(cpu.physicalCores).arg(cpu.logicalCores);
        }
        if (cpu.hybrid && (cpu.performanceCores > 0 || cpu.efficiencyCores > 0)) {
            first += tr("（P核 %1 + E核 %2）").arg(cpu.performanceCores).arg(cpu.efficiencyCores);
        } else if (cpu.hybrid) {
            first += tr("（混合架构 P/E 核）");
        }
        lines << first;

        QStringList detail;
        if (cpu.baseFrequencyMHz) {
            detail << tr("基础 %1 MHz").arg(*cpu.baseFrequencyMHz);
        }
        if (cpu.maxFrequencyMHz) {
            detail << tr("最大 %1 MHz").arg(*cpu.maxFrequencyMHz);
        }
        if (cpu.l2CacheKiB > 0) {
            detail << tr("L2 %1 KiB").arg(cpu.l2CacheKiB);
        }
        if (cpu.l3CacheKiB > 0) {
            detail << tr("L3 %1 MB").arg(cpu.l3CacheKiB / 1024.0, 0, 'f', 1);
        }
        if (cpu.tdpWatts) {
            detail << tr("TDP %1 W").arg(*cpu.tdpWatts);
        }
        if (!detail.isEmpty()) {
            lines << detail.join("，");
        }

        if (!cpu.keyFlags.empty()) {
            QStringList flags;
            for (const auto& f : cpu.keyFlags) {
                flags << QString::fromStdString(f).toUpper();
            }
            lines << tr("指令集: %1").arg(flags.join(" / "));
        }
        return lines.join("\n");
    }

    // 回退：注册表 + GetLogicalProcessorInformation
#ifdef Q_OS_WIN
    // 从注册表读取CPU名称
    QString cpuName;
    QSettings reg(R"(HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\CentralProcessor\0)", QSettings::NativeFormat);
    cpuName = reg.value("ProcessorNameString").toString();
    if (cpuName.isEmpty()) cpuName = tr("未知CPU");

    // 获取核心数和逻辑处理器数
    DWORD returnLength = 0;
    GetLogicalProcessorInformation(nullptr, &returnLength);
    if (returnLength == 0) {
        return cpuName;  // API 未提供缓冲区大小，跳过核数统计
    }
    std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> buffer(returnLength / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));

    int physicalCores = 0;
    int logicalProcessors = 0;

    if (GetLogicalProcessorInformation(buffer.data(), &returnLength)) {
        for (const auto& info : buffer) {
            if (info.Relationship == RelationProcessorCore) {
                physicalCores++;
                // 统计该核心对应的逻辑处理器数
                // ProcessorMask 是位掩码，计算置位位数
                ULONG_PTR mask = info.ProcessorMask;
                int count = 0;
                while (mask) {
                    if (mask & 1) count++;
                    mask >>= 1;
                }
                logicalProcessors += count;
            }
        }
    }

    if (physicalCores > 0 && logicalProcessors > 0) {
        return tr("%1，%2核/%3线程").arg(cpuName).arg(physicalCores).arg(logicalProcessors);
    }
    return cpuName;
#else
    return tr("未知CPU");
#endif
}
QString SystemInfoWidget::getMemoryInfo() const {
    QStringList lines;
    // 总量：hwinfo（SMBIOS 口径）优先；使用率/可用量仍取 GlobalMemoryStatusEx
    const bool haveTotal = staticInfo_.ramTotalBytes.has_value();
    const double hwTotalGB = haveTotal ? *staticInfo_.ramTotalBytes / (1024.0 * 1024.0 * 1024.0) : 0.0;
#ifdef Q_OS_WIN
    MEMORYSTATUSEX statex;
    statex.dwLength = sizeof(statex);
    if (GlobalMemoryStatusEx(&statex)) {
        const double totalGB = haveTotal
                                   ? hwTotalGB
                                   : static_cast<double>(statex.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
        const double availGB = static_cast<double>(statex.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
        lines << tr("总内存 %1 GB，可用 %2 GB (使用率 %3%)")
                     .arg(totalGB, 0, 'f', 2)
                     .arg(availGB, 0, 'f', 2)
                     .arg(statex.dwMemoryLoad);
    }
#endif
    if (lines.isEmpty() && haveTotal) {
        lines << tr("总内存 %1 GB").arg(hwTotalGB, 0, 'f', 2);
    }
    // 插槽数 / 主板支持的最大容量（SMBIOS）
    {
        QStringList meta;
        if (staticInfo_.ramSlots) {
            meta << tr("插槽 %1 个").arg(*staticInfo_.ramSlots);
        }
        if (staticInfo_.ramMaxCapacityBytes) {
            meta << tr("最大支持 %1 GB").arg(*staticInfo_.ramMaxCapacityBytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 0);
        }
        if (!meta.isEmpty()) {
            lines << meta.join("，");
        }
    }
    // 内存条明细（SMBIOS；hwinfo 提供，拿不到时无此段）
    int idx = 1;
    for (const auto& m : staticInfo_.ramModules) {
        QStringList parts;
        if (m.sizeBytes && *m.sizeBytes > 0) {
            parts << tr("%1 GB").arg(*m.sizeBytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 1);
        }
        if (m.type) {
            parts << QString::fromStdString(*m.type);
        }
        if (m.frequencyMHz && *m.frequencyMHz > 0) {
            parts << tr("%1 MT/s").arg(*m.frequencyMHz);
        }
        if (m.formFactor) {
            parts << QString::fromStdString(*m.formFactor);
        }
        if (m.position) {
            parts << QString::fromStdString(*m.position);
        }
        if (m.vendor && !m.vendor->empty()) {
            parts << QString::fromStdString(*m.vendor);
        }
        if (!parts.isEmpty()) {
            lines << tr("内存条 %1: %2").arg(idx++).arg(parts.join(" / "));
        }
    }
    return lines.isEmpty() ? tr("未知内存") : lines.join("\n");
}
QString SystemInfoWidget::getDiskInfo() const {
    // 首选：hwinfo 物理盘（型号/总线，可识别 NVMe）+ 挂载点容量
    if (!staticInfo_.disks.empty()) {
        QStringList lines;
        for (const auto& d : staticInfo_.disks) {
            QString model = QString::fromStdString(d.model);
            if (model.isEmpty()) {
                model = tr("未知型号磁盘");
            }
            QString head = tr("%1（%2，容量 %3 GB）")
                               .arg(model, QString::fromStdString(d.bus))
                               .arg(d.sizeBytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 0);
            lines << head;
            for (const auto& mp : d.mounts) {
                if (mp.totalBytes == 0) {
                    continue;
                }
                lines << tr("  %1%2 总量 %3 GB，剩余 %4 GB")
                           .arg(QString::fromStdString(mp.path),
                                mp.filesystem ? QStringLiteral("（%1）").arg(QString::fromStdString(*mp.filesystem))
                                              : QString())
                           .arg(mp.totalBytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 1)
                           .arg(mp.freeBytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 1);
            }
        }
        if (!lines.isEmpty()) {
            return lines.join("\n");
        }
    }

    // 回退：逻辑盘符枚举
#ifdef Q_OS_WIN
    QStringList lines;
    DWORD drives = GetLogicalDrives();
    for (char letter = 'A'; letter <= 'Z'; letter++) {
        if (drives & 1) {
            QString root = QString("%1:\\").arg(letter);
            UINT type = GetDriveTypeW((LPCWSTR)root.utf16());
            if (type == DRIVE_FIXED) { // 仅显示固定磁盘
                ULARGE_INTEGER freeBytesAvailable, totalNumberOfBytes, totalNumberOfFreeBytes;
                if (GetDiskFreeSpaceExW((LPCWSTR)root.utf16(), &freeBytesAvailable, &totalNumberOfBytes, &totalNumberOfFreeBytes)) {
                    double totalGB = static_cast<double>(totalNumberOfBytes.QuadPart) / (1024.0 * 1024.0 * 1024.0);
                    double freeGB = static_cast<double>(totalNumberOfFreeBytes.QuadPart) / (1024.0 * 1024.0 * 1024.0);
                    lines << tr("%1: 总量 %2 GB，剩余 %3 GB").arg(root).arg(totalGB, 0, 'f', 1).arg(freeGB, 0, 'f', 1);
                }
            }
        }
        drives >>= 1;
    }
    return lines.isEmpty() ? tr("未检测到固定磁盘") : lines.join("\n");
#endif
    return tr("不支持的平台");
}
QString SystemInfoWidget::getGPUInfo() const {
    // 首选：hwinfo（驱动/显存/核显独显/架构/PCIe/计算 API，后端尽力填充）
    if (!staticInfo_.gpus.empty()) {
        QStringList lines;
        for (const auto& g : staticInfo_.gpus) {
            QString name = QString::fromStdString(!g.name.empty() ? g.name : g.vendor);
            if (name.isEmpty()) {
                continue;
            }
            QString typeStr;
            switch (g.type) {
                case 1: typeStr = tr("核显"); break;
                case 2: typeStr = tr("独显"); break;
                case 3: typeStr = tr("虚拟"); break;
                default: typeStr = tr("未知类型"); break;
            }
            QStringList meta;
            meta << typeStr;
            if (g.driverVersion) {
                meta << tr("驱动 %1").arg(QString::fromStdString(*g.driverVersion));
            }
            if (g.dedicatedMemoryBytes && *g.dedicatedMemoryBytes > 0) {
                meta << tr("显存 %1 GB").arg(*g.dedicatedMemoryBytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 1);
            }
            if (g.memoryType) {
                meta << QString::fromStdString(*g.memoryType);
            }
            if (g.memoryBusWidthBits) {
                meta << tr("%1-bit").arg(*g.memoryBusWidthBits);
            }
            if (g.architecture) {
                meta << QString::fromStdString(*g.architecture);
            }
            if (g.computeUnits) {
                meta << tr("%1 计算单元").arg(*g.computeUnits);
            }
            if (g.cores) {
                meta << tr("%1 CUDA/流处理器").arg(*g.cores);
            }
            if (g.computeCapability) {
                meta << tr("CC %1").arg(QString::fromStdString(*g.computeCapability));
            }
            if (g.vbiosVersion) {
                meta << tr("VBIOS %1").arg(QString::fromStdString(*g.vbiosVersion));
            }
            if (g.maxFrequencyMHz) {
                meta << tr("最高 %1 MHz").arg(*g.maxFrequencyMHz);
            }
            if (g.pcieGen && g.pcieWidth) {
                meta << tr("PCIe %1.0 x%2").arg(*g.pcieGen).arg(*g.pcieWidth);
            }
            if (g.l2CacheBytes && *g.l2CacheBytes > 0) {
                meta << tr("L2 %1 MB").arg(*g.l2CacheBytes / (1024.0 * 1024.0), 0, 'f', 1);
            }
            if (g.computeApis) {
                meta << QString::fromStdString(*g.computeApis);
            }
            if (g.pciAddress) {
                meta << tr("PCI %1").arg(QString::fromStdString(*g.pciAddress));
            }
            const QString line = tr("%1（%2）").arg(name, meta.join("，"));
            if (!lines.contains(line)) {
                lines << line;
            }
        }
        if (!lines.isEmpty()) {
            return lines.join("；\n");
        }
    }

    // 回退：EnumDisplayDevices + 注册表驱动版本
#ifdef Q_OS_WIN
    QStringList gpus;
    DISPLAY_DEVICEW dd;
    ZeroMemory(&dd, sizeof(dd));
    dd.cb = sizeof(dd);

    for (int i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); ++i) {
        if (dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) {
            continue;
        }

        QString gpuName = QString::fromWCharArray(dd.DeviceString);
        QString driverVersion = tr("未知版本");

        // 尝试从注册表获取驱动版本
        // DeviceKey 类似于 \Registry\Machine\System\CurrentControlSet\Control\Video\{GUID}\0000
        QString deviceKey = QString::fromWCharArray(dd.DeviceKey);

        // 转换格式：将 \Registry\Machine 替换为 HKEY_LOCAL_MACHINE
        if (deviceKey.startsWith(QLatin1String("\\Registry\\Machine"), Qt::CaseInsensitive)) {
            deviceKey.replace(0, 17, "HKEY_LOCAL_MACHINE");
        }

        if (!deviceKey.isEmpty()) {
            QSettings reg(deviceKey, QSettings::NativeFormat);
            QString ver = reg.value("DriverVersion").toString();
            if (!ver.isEmpty()) {
                driverVersion = ver;
            }
        }

        QString info = tr("%1 (驱动: %2)").arg(gpuName, driverVersion);
        if (!gpuName.isEmpty() && !gpus.contains(info)) {
            gpus << info;
        }
    }

    if (!gpus.isEmpty()) {
        return gpus.join("；\n");
    }
#endif
    return tr("未知显卡");
}
#ifdef Q_OS_WIN
// 函数级注释：收集各网卡 IPv4 网关（friendly name → 网关列表），合并进 hwinfo 网卡信息
static QHash<QString, QStringList> collectAdaptersGateways() {
    QHash<QString, QStringList> result;
    typedef ULONG (WINAPI *GetAdaptersAddressesPtr)(ULONG, ULONG, PVOID, PIP_ADAPTER_ADDRESSES, PULONG);
    HMODULE hLib = LoadLibraryW(L"iphlpapi.dll");
    if (!hLib) {
        return result;
    }
    auto pGetAdaptersAddresses = reinterpret_cast<GetAdaptersAddressesPtr>(
        GetProcAddress(hLib, "GetAdaptersAddresses"));
    if (!pGetAdaptersAddresses) {
        FreeLibrary(hLib);
        return result;
    }
    ULONG outBufLen = 15000;
    PIP_ADAPTER_ADDRESSES pAddresses = (PIP_ADAPTER_ADDRESSES)malloc(outBufLen);
    ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_UNICAST;
    if (pGetAdaptersAddresses(AF_INET, flags, NULL, pAddresses, &outBufLen) == ERROR_BUFFER_OVERFLOW) {
        free(pAddresses);
        pAddresses = (PIP_ADAPTER_ADDRESSES)malloc(outBufLen);
    }
    if (!pAddresses) {  // 分配失败防御（首配或扩容重配）
        FreeLibrary(hLib);
        return result;
    }
    if (pGetAdaptersAddresses(AF_INET, flags, NULL, pAddresses, &outBufLen) == ERROR_BUFFER_OVERFLOW) {
        free(pAddresses);
        pAddresses = (PIP_ADAPTER_ADDRESSES)malloc(outBufLen);
        if (!pAddresses) {
            FreeLibrary(hLib);
            return result;
        }
    }
    if (pGetAdaptersAddresses(AF_INET, flags, NULL, pAddresses, &outBufLen) == NO_ERROR) {
        for (PIP_ADAPTER_ADDRESSES cur = pAddresses; cur; cur = cur->Next) {
            if (cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK || cur->OperStatus != IfOperStatusUp) {
                continue;
            }
            const QString name = QString::fromWCharArray(cur->FriendlyName);
            QStringList gws;
            for (PIP_ADAPTER_GATEWAY_ADDRESS gw = cur->FirstGatewayAddress; gw; gw = gw->Next) {
                if (gw->Address.lpSockaddr->sa_family != AF_INET) continue;
                sockaddr_in* sa_in = (sockaddr_in*)gw->Address.lpSockaddr;
                const auto& a = sa_in->sin_addr;
                gws << QString("%1.%2.%3.%4")
                           .arg(a.S_un.S_un_b.s_b1).arg(a.S_un.S_un_b.s_b2)
                           .arg(a.S_un.S_un_b.s_b3).arg(a.S_un.S_un_b.s_b4);
            }
            if (!gws.isEmpty()) {
                result[name] = gws;
            }
        }
    }
    if (pAddresses) free(pAddresses);
    FreeLibrary(hLib);
    return result;
}
#endif
QString SystemInfoWidget::getNetworkInfo() const {
    // 首选：hwinfo 网卡列表（名称/描述/MAC/IPv4/IPv6），网关经 Windows API 合并
    if (!staticInfo_.nics.empty()) {
        QStringList lines;
#ifdef Q_OS_WIN
        const QHash<QString, QStringList> gateways = collectAdaptersGateways();
#endif
        for (const auto& n : staticInfo_.nics) {
            if (!n.up || n.ipv4.empty()) {
                continue;
            }
            QString name = QString::fromStdString(n.name);
            if (!n.description.empty()) {
                name += QStringLiteral("（") + QString::fromStdString(n.description) + QStringLiteral("）");
            }
            QStringList body;
            for (const auto& ip : n.ipv4) {
                body << tr("  IP: %1").arg(QString::fromStdString(ip));
            }
            for (const auto& ip : n.ipv6) {
                body << tr("  IPv6: %1").arg(QString::fromStdString(ip));
            }
            if (n.mac) {
                body << tr("  MAC: %1").arg(QString::fromStdString(*n.mac));
            }
#ifdef Q_OS_WIN
            const auto gwIt = gateways.constFind(QString::fromStdString(n.name));
            if (gwIt != gateways.constEnd()) {
                body << tr("  网关: %1").arg(gwIt->join(", "));
            }
#endif
            if (!body.isEmpty()) {
                lines << name + ":\n" + body.join("\n");
            }
        }
        if (!lines.isEmpty()) {
            return lines.join("\n");
        }
    }

    // 回退：GetAdaptersAddresses 全量采集（含掩码/网关）
#ifdef Q_OS_WIN
    QStringList lines;

    // 动态加载 iphlpapi.dll 以避免链接依赖
    typedef ULONG (WINAPI *GetAdaptersAddressesPtr)(ULONG, ULONG, PVOID, PIP_ADAPTER_ADDRESSES, PULONG);
    HMODULE hLib = LoadLibraryW(L"iphlpapi.dll");
    if (!hLib) return tr("无法加载网络库");

    GetAdaptersAddressesPtr pGetAdaptersAddresses = (GetAdaptersAddressesPtr)GetProcAddress(hLib, "GetAdaptersAddresses");
    if (!pGetAdaptersAddresses) {
        FreeLibrary(hLib);
        return tr("无法获取网络函数");
    }

    ULONG outBufLen = 15000;
    PIP_ADAPTER_ADDRESSES pAddresses = (PIP_ADAPTER_ADDRESSES)malloc(outBufLen);
    ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST;
    if (!pAddresses) {
        FreeLibrary(hLib);
        return tr("内存分配失败");
    }
    if (pGetAdaptersAddresses(AF_INET, flags, NULL, pAddresses, &outBufLen) == ERROR_BUFFER_OVERFLOW) {
        free(pAddresses);
        pAddresses = (PIP_ADAPTER_ADDRESSES)malloc(outBufLen);
        if (!pAddresses) {
            FreeLibrary(hLib);
            return tr("内存分配失败");
        }
    }

    if (pGetAdaptersAddresses(AF_INET, flags, NULL, pAddresses, &outBufLen) == NO_ERROR) {
        PIP_ADAPTER_ADDRESSES pCurrAddresses = pAddresses;
        while (pCurrAddresses) {
            if (pCurrAddresses->IfType != IF_TYPE_SOFTWARE_LOOPBACK &&
                pCurrAddresses->OperStatus == IfOperStatusUp) {

                QString name = QString::fromWCharArray(pCurrAddresses->FriendlyName);
                QStringList ips;
                QStringList gateways;

                // 获取IP地址
                PIP_ADAPTER_UNICAST_ADDRESS pUnicast = pCurrAddresses->FirstUnicastAddress;
                while (pUnicast) {
                    if (pUnicast->Address.lpSockaddr->sa_family == AF_INET) {
                        sockaddr_in* sa_in = (sockaddr_in*)pUnicast->Address.lpSockaddr;
                        const auto& addr = sa_in->sin_addr;
                        QString ipStr = QString("%1.%2.%3.%4")
                                        .arg(addr.S_un.S_un_b.s_b1)
                                        .arg(addr.S_un.S_un_b.s_b2)
                                        .arg(addr.S_un.S_un_b.s_b3)
                                        .arg(addr.S_un.S_un_b.s_b4);

                        // 计算子网掩码
                        ULONG prefixLen = pUnicast->OnLinkPrefixLength;
                        uint32_t maskVal = 0;
                        if (prefixLen > 0 && prefixLen <= 32) {
                            maskVal = 0xFFFFFFFF << (32 - prefixLen);
                        }
                        QString maskStr = QString("%1.%2.%3.%4")
                                          .arg((maskVal >> 24) & 0xFF)
                                          .arg((maskVal >> 16) & 0xFF)
                                          .arg((maskVal >> 8) & 0xFF)
                                          .arg(maskVal & 0xFF);

                        // New format: Subnet mask on new line
                        ips << tr("  IP: %1\n  掩码: %2").arg(ipStr, maskStr);
                    }
                    pUnicast = pUnicast->Next;
                }

                // 获取网关
                PIP_ADAPTER_GATEWAY_ADDRESS pGateway = pCurrAddresses->FirstGatewayAddress;
                while (pGateway) {
                    if (pGateway->Address.lpSockaddr->sa_family == AF_INET) {
                        sockaddr_in* sa_in = (sockaddr_in*)pGateway->Address.lpSockaddr;
                        const auto& addr = sa_in->sin_addr;
                        QString gwStr = QString("%1.%2.%3.%4")
                                        .arg(addr.S_un.S_un_b.s_b1)
                                        .arg(addr.S_un.S_un_b.s_b2)
                                        .arg(addr.S_un.S_un_b.s_b3)
                                        .arg(addr.S_un.S_un_b.s_b4);
                        gateways << gwStr;
                    }
                    pGateway = pGateway->Next;
                }

                if (!ips.isEmpty()) {
                    QString info = QString("%1:\n%2").arg(name, ips.join("\n"));
                    if (!gateways.isEmpty()) {
                        info += tr("\n  网关: %1").arg(gateways.join(", "));
                    }
                    lines << info;
                }
            }
            pCurrAddresses = pCurrAddresses->Next;
        }
    }

    if (pAddresses) free(pAddresses);
    FreeLibrary(hLib);

    return lines.isEmpty() ? tr("无活跃网络连接") : lines.join("\n");
#endif
    return tr("不支持的平台");
}
/**
 * 函数级注释：运行外部程序并抓取输出（stdout+stderr）
 */
static QString runAndCapture(const QString& program, const QStringList& args, int timeoutMs, QString* errorOut = nullptr)
{
    QProcess proc;
    proc.setProgram(program);
    proc.setArguments(args);
    proc.start();
    if (!proc.waitForStarted(timeoutMs)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SystemInfoWidget", "启动失败: %1").arg(program);
        }
        return QString();
    }
    // 【幽灵 socket 治本 2026-11-13】短命命令也纳入陪葬 job（纵深防御）
    ms::assignChildToJob(static_cast<unsigned long>(proc.processId()));
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SystemInfoWidget", "执行超时: %1").arg(program);
        }
        return QString();
    }
    const QString out = QString::fromLocal8Bit(proc.readAllStandardOutput());
    const QString err = QString::fromLocal8Bit(proc.readAllStandardError());
    return (out + err).trimmed();
}

/**
 * 函数级注释：打印 OpenCV 的 GPU 能力信息（CUDA/OpenCL/UMat），返回可展示的文本
 */
static QString PrintOpenCvGpuCapabilities()
{
    QStringList lines;
    lines << QCoreApplication::translate("SystemInfoWidget", "OpenCV 版本: %1").arg(QString::fromLatin1(CV_VERSION));

    const QString buildInfo = QString::fromLocal8Bit(cv::getBuildInformation().c_str());
    const bool buildCuda = buildInfo.contains(QStringLiteral("NVIDIA CUDA: YES"), Qt::CaseInsensitive);
    const bool buildOpenCL = buildInfo.contains(QStringLiteral("OpenCL: YES"), Qt::CaseInsensitive);
    lines << QStringLiteral("Build CUDA: %1").arg(buildCuda ? "YES" : "NO");
    lines << QStringLiteral("Build OpenCL: %1").arg(buildOpenCL ? "YES" : "NO");

    int cudaCount = 0;
    QString cudaError;
    try {
        cudaCount = cv::cuda::getCudaEnabledDeviceCount();
    } catch (const cv::Exception& e) {
        cudaError = QString::fromLocal8Bit(e.what());
    }
    if (cudaError.isEmpty()) {
        lines << QCoreApplication::translate("SystemInfoWidget", "CUDA 设备数: %1").arg(cudaCount);
    } else {
        lines << QCoreApplication::translate("SystemInfoWidget", "CUDA 探测异常: %1").arg(cudaError);
    }

    const bool haveOpenCL = cv::ocl::haveOpenCL();
    lines << QCoreApplication::translate("SystemInfoWidget", "OpenCL 可用(运行时): %1").arg(haveOpenCL ? "YES" : "NO");
    if (haveOpenCL) {
        cv::ocl::setUseOpenCL(true);
        lines << QCoreApplication::translate("SystemInfoWidget", "OpenCL 已启用: %1").arg(cv::ocl::useOpenCL() ? "YES" : "NO");

        cv::ocl::Context ctx;
        if (ctx.create(cv::ocl::Device::TYPE_ALL) && ctx.ndevices() > 0) {
            const auto dev = ctx.device(0);
            lines << QCoreApplication::translate("SystemInfoWidget", "OpenCL 设备: %1").arg(QString::fromLocal8Bit(dev.name().c_str()));
            lines << QCoreApplication::translate("SystemInfoWidget", "OpenCL 厂商: %1").arg(QString::fromLocal8Bit(dev.vendorName().c_str()));
        } else {
            lines << QCoreApplication::translate("SystemInfoWidget", "OpenCL 设备: 未能创建 Context");
        }
    }

    return lines.join("\n");
}

/**
 * 函数级注释：获取主板信息（hwinfo：厂商/型号/版本/BIOS 固件厂商+版本+日期）
 */
QString SystemInfoWidget::getMainboardInfo() const {
    QStringList parts;
    if (staticInfo_.boardVendor) {
        parts << QString::fromStdString(*staticInfo_.boardVendor);
    }
    if (staticInfo_.boardName) {
        parts << QString::fromStdString(*staticInfo_.boardName);
    }
    if (staticInfo_.boardVersion) {
        parts << tr("v%1").arg(QString::fromStdString(*staticInfo_.boardVersion));
    }
    if (staticInfo_.boardFirmwareVendor) {
        parts << tr("BIOS: %1").arg(QString::fromStdString(*staticInfo_.boardFirmwareVendor));
    }
    if (staticInfo_.boardFirmwareVersion) {
        parts << tr("版本 %1").arg(QString::fromStdString(*staticInfo_.boardFirmwareVersion));
    }
    if (staticInfo_.boardFirmwareDate) {
        parts << tr("(%1)").arg(QString::fromStdString(*staticInfo_.boardFirmwareDate));
    }
    return parts.isEmpty() ? tr("未知主板") : parts.join(" ");
}

/**
 * 函数级注释：获取电池信息（hwinfo；台式机/外接供电时为空提示）
 */
QString SystemInfoWidget::getBatteryInfo() const {
    if (staticInfo_.batteries.empty()) {
        return tr("无电池（台式机或外接供电）");
    }
    QStringList lines;
    const bool multi = staticInfo_.batteries.size() > 1;
    int idx = 1;
    for (const auto& b : staticInfo_.batteries) {
        QStringList parts;
        if (b.technology) {
            parts << QString::fromStdString(*b.technology);
        }
        if (b.designCapacityWh && *b.designCapacityWh > 0) {
            parts << tr("设计 %1 Wh").arg(*b.designCapacityWh, 0, 'f', 1);
        }
        if (b.fullChargeWh && *b.fullChargeWh > 0) {
            parts << tr("满充 %1 Wh").arg(*b.fullChargeWh, 0, 'f', 1);
            if (b.designCapacityWh && *b.designCapacityWh > 0) {
                // 健康度 = 满充容量 / 设计容量
                parts << tr("健康度 %1%").arg(*b.fullChargeWh / *b.designCapacityWh * 100.0, 0, 'f', 0);
            }
        }
        if (b.chargePercent) {
            parts << tr("当前 %1%").arg(*b.chargePercent, 0, 'f', 0);
        }
        if (!b.state.empty()) {
            parts << QString::fromStdString(b.state);
        }
        if (!parts.isEmpty()) {
            // 单电池不带序号，多电池才编号区分
            lines << (multi ? tr("电池 %1: %2").arg(idx++).arg(parts.join("，"))
                            : parts.join("，"));
        }
    }
    return lines.isEmpty() ? tr("电池信息不可用") : lines.join("\n");
}
// 函数级注释：获取显示器信息（Qt 多屏：分辨率/刷新率/DPI/缩放）
QString SystemInfoWidget::getDisplayInfo() const {
    const auto screens = QGuiApplication::screens();
    QStringList lines;
    lines << tr("屏幕数量: %1").arg(screens.size());
    int idx = 1;
    for (const QScreen* s : screens) {
        const QRect g = s->geometry();
        QString line = tr("屏幕 %1: %2 %3×%4 @ %5 Hz，DPI %6，缩放 %7x")
                           .arg(idx++)
                           .arg(s->name(),
                                QString::number(g.width()),
                                QString::number(g.height()),
                                QString::number(s->refreshRate(), 'f', 1),
                                QString::number(s->logicalDotsPerInch(), 'f', 0),
                                QString::number(s->devicePixelRatio(), 'f', 1));
        if (s == QGuiApplication::primaryScreen()) {
            line += tr("（主屏）");
        }
        lines << line;
    }
    return lines.join("\n");
}

/**
 * 函数级注释：获取 OpenCV 的 GPU 能力信息（CUDA/OpenCL/UMat）
 */
QString SystemInfoWidget::getOpenCvInfo() const
{
    return PrintOpenCvGpuCapabilities();
}

/**
 * 函数级注释：获取系统可调用的 FFmpeg 可执行文件信息（路径与版本）
 */
QString SystemInfoWidget::getFfmpegInfo() const
{
    QStringList lines;

    QString ffmpegExePath;
    QString ffmpegVersionLine;

#ifdef Q_OS_WIN
    auto findLoadedFfmpegDllPath = []() -> QString {
        // 候选 DLL 按本项目实际依赖版本优先（FFmpeg 8.x → 62 系），再兼容旧版
        const wchar_t* candidates[] = {
            L"avcodec-62.dll",
            L"avformat-62.dll",
            L"avutil-60.dll",
            L"swscale-9.dll",
            L"swresample-6.dll",
            L"avcodec-61.dll",
            L"avformat-61.dll",
            L"avutil-59.dll",
            L"swscale-8.dll",
            L"swresample-5.dll",
            L"avcodec-60.dll",
            L"avformat-60.dll",
            L"avutil-58.dll",
        };

        for (const auto* name : candidates) {
            HMODULE mod = GetModuleHandleW(name);
            if (!mod) {
                continue;
            }
            wchar_t buf[MAX_PATH] = {0};
            const DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
            if (len > 0) {
                return QString::fromWCharArray(buf, static_cast<int>(len));
            }
        }
        return QString();
    };

    const QString ffmpegDllPath = findLoadedFfmpegDllPath();
    if (!ffmpegDllPath.isEmpty()) {
        const QFileInfo dllInfo(ffmpegDllPath);
        const QString dllDir = dllInfo.absolutePath();
        const QString candidateExe = dllDir + QLatin1String("/ffmpeg.exe");
        if (QFileInfo::exists(candidateExe)) {
            ffmpegExePath = candidateExe;
        }
        if (ffmpegExePath.isEmpty()) {
            lines << QStringLiteral("FFmpeg DLL: %1").arg(ffmpegDllPath);
        }
    }
#endif

    if (ffmpegExePath.isEmpty()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        const QStringList candidates = {
            appDir + QLatin1String("/ffmpeg.exe"),
            appDir + QLatin1String("/bin/ffmpeg.exe"),
            appDir + QLatin1String("/ffmpeg/bin/ffmpeg.exe"),
            appDir + QLatin1String("/../ffmpeg/bin/ffmpeg.exe"),
            appDir + QLatin1String("/../bin/ffmpeg.exe"),
        };
        for (const auto& c : candidates) {
            if (QFileInfo::exists(c)) {
                ffmpegExePath = QFileInfo(c).absoluteFilePath();
                break;
            }
        }
    }

    if (ffmpegExePath.isEmpty()) {
        lines << tr("ffmpeg 路径: 未找到（未使用系统 PATH）");
        lines << tr("ffmpeg 版本: 未知");
        return lines.join("\n");
    }

    lines << tr("ffmpeg 路径: %1").arg(ffmpegExePath);

    QString err;
    const QString raw = runAndCapture(ffmpegExePath, {QStringLiteral("-version")}, 2000, &err);
    if (!raw.isEmpty()) {
        ffmpegVersionLine = raw.split('\n').value(0).trimmed();
    }

    if (!ffmpegVersionLine.isEmpty()) {
        lines << tr("ffmpeg 版本: %1").arg(ffmpegVersionLine);
    } else if (!err.isEmpty()) {
        lines << tr("ffmpeg 版本: 获取失败（%1）").arg(err);
    } else {
        lines << tr("ffmpeg 版本: 未知");
    }

    return lines.join("\n");
}
