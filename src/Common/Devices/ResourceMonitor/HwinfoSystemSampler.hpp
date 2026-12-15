//
// Created by Codex on 2026/12/15.
//
// 系统级资源采样桥接（基于 3rdParty/hwinfo v2）
//
// 【为什么需要这个桥接层】
// hwinfo v2 的公共头依赖 C++23（std::expected/std::format），而本项目统一按
// C++20 编译。此 TU 在 CMake 中单独按 C++23 编译（见 CMakeLists
// set_source_files_properties），对项目其余部分只暴露本头文件的 C++20 结构体，
// hwinfo 头不外泄，避免拉高全项目语言标准。

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// 一次整机资源快照。连续调用时区间值（cpuLoad）为"距上次采样"的均值，
// 其余为瞬时值。字段用 std::optional 表达"平台/驱动未提供"。
struct SystemResourceSnapshot {
    std::optional<double> cpuLoad = std::nullopt;          // 整机 CPU 利用率 [0,1]
    std::uint64_t memTotalBytes = 0;                       // 物理内存总量
    std::optional<std::uint64_t> memUsedBytes = std::nullopt;  // 已用 = total - available
    std::optional<double> gpuUtilization = std::nullopt;   // 首块 GPU 利用率 [0,1]
    std::optional<std::uint64_t> gpuMemUsedBytes = std::nullopt;   // 显存已用
    std::optional<std::uint64_t> gpuMemTotalBytes = std::nullopt;  // 显存总量
};

// 函数级注释：采样整机 CPU/内存/GPU 资源；实现见 HwinfoSystemSampler.cpp（C++23 TU）
SystemResourceSnapshot SampleSystemResources();

// ============ 静态硬件信息（hwinfo v2，跨平台；字段缺失 = 平台未提供） ============

// CPU 静态信息
struct StaticCpuInfo {
    std::string vendor;                 // 厂商，如 GenuineIntel / AuthenticAMD
    std::string model;                  // 型号名，如 "12th Gen Intel Core i7-12700"
    std::uint32_t physicalCores = 0;    // 物理核
    std::uint32_t logicalCores = 0;     // 逻辑处理器（线程）
    bool hybrid = false;                // 大小核混合（Intel P/E-core 等）
    std::uint32_t performanceCores = 0; // P 核数量（hybrid 时有意义）
    std::uint32_t efficiencyCores = 0;  // E 核数量
    std::uint32_t l2CacheKiB = 0;       // 每核 L2 缓存（首核口径）
    std::uint32_t l3CacheKiB = 0;       // L3 缓存
    std::optional<std::uint32_t> baseFrequencyMHz;   // 基础频率（首核）
    std::optional<std::uint32_t> maxFrequencyMHz;    // 最大频率
    std::optional<std::uint32_t> tdpWatts;           // TDP（Linux RAPL；多数 Windows 平台无）
    std::vector<std::string> keyFlags;               // 关键指令集摘要（avx2/avx512/neon…）
};

// 单条内存条（SMBIOS；拿不到时空）
struct StaticRamModule {
    std::optional<std::string> vendor;          // 内存条厂商
    std::optional<std::string> type;            // 如 DDR4 / DDR5
    std::optional<std::uint64_t> sizeBytes;     // 容量
    std::optional<std::uint32_t> frequencyMHz;  // 配置频率（MT/s 口径）
    std::optional<std::string> formFactor;      // DIMM / SODIMM / 板载焊接…
    std::optional<std::string> position;        // 插槽位，如 "DIMM A1" / "BANK 0"
};

// GPU 静态信息
struct StaticGpuInfo {
    std::string vendor;
    std::string name;
    int type = 0;                                       // 0未知 1核显 2独显 3虚拟
    std::optional<std::string> driverVersion;           // 厂商驱动版本
    std::optional<std::uint64_t> dedicatedMemoryBytes;  // 独立显存
    std::optional<std::uint64_t> sharedMemoryBytes;     // 共享显存（核显从主存借用）
    std::optional<std::string> pciAddress;              // PCI 地址 "0000:01:00.0"
    std::optional<std::string> architecture;            // 如 Ada Lovelace / RDNA3
    std::optional<std::uint32_t> computeUnits;          // 计算单元/CU
    std::optional<std::uint32_t> cores;                 // CUDA/流处理器核数（NVML/ADLX 提供）
    std::optional<std::string> computeCapability;       // CUDA compute capability，如 "8.6"
    std::optional<std::string> vbiosVersion;            // VBIOS
    std::optional<std::string> memoryType;              // GDDR6 / HBM…
    std::optional<std::uint32_t> memoryBusWidthBits;    // 位宽
    std::optional<std::uint64_t> l2CacheBytes;          // L2 缓存
    std::optional<std::uint32_t> maxFrequencyMHz;       // 最大频率
    std::optional<std::uint32_t> pcieGen;               // PCIe 代数
    std::optional<std::uint32_t> pcieWidth;             // PCIe 通道数
    std::optional<std::string> computeApis;             // "CUDA 12.8 / OpenCL 3.0"
};

// 挂载点容量（free/total 经 std::filesystem::space 实时获取）
struct StaticMountInfo {
    std::string path;               // 挂载路径，如 "C:\"
    std::optional<std::string> filesystem;  // 文件系统类型，如 NTFS / ext4
    std::uint64_t totalBytes = 0;
    std::uint64_t freeBytes = 0;
};

struct StaticDiskInfo {
    std::string model;              // 型号（vendor+model 拼接）
    std::string bus;                // NVMe / SATA / USB / ...
    std::optional<std::string> serialNumber;
    std::uint64_t sizeBytes = 0;    // 物理容量
    std::vector<StaticMountInfo> mounts;
};

// 网卡
struct StaticNicInfo {
    std::string name;
    std::string description;
    std::optional<std::string> mac;
    std::vector<std::string> ipv4;
    std::vector<std::string> ipv6;
    bool up = false;
};

// 电池（笔记本；无电池时空）
struct StaticBatteryInfo {
    std::optional<std::string> vendor;
    std::optional<std::string> model;
    std::optional<std::string> technology;      // Li-ion / Li-poly
    std::optional<double> designCapacityWh;     // 设计容量
    std::optional<double> fullChargeWh;         // 满充容量（可评估电池健康度）
    std::optional<double> chargePercent;        // 当前电量 [0,100]
    std::string state;                          // charging/discharging/full/…
};

// 一次整机静态信息快照（弹窗打开时采集一次即可）
struct SystemStaticInfo {
    // OS
    std::string osName;             // 如 "Microsoft Windows 11 Pro"
    std::string osVersion;          // 如 "10.0.22631"
    std::string osArchitecture;     // 如 "x86_64"
    std::optional<std::string> osBuild;
    std::optional<std::string> osMarketingName;  // 如 "24H2"
    std::optional<std::string> osKernel;         // 内核版本
    std::optional<std::uint32_t> osBits;         // 32/64
    std::optional<std::string> hypervisor;       // 检测到的虚拟化层（裸机为空）
    // CPU / RAM
    StaticCpuInfo cpu;
    std::optional<std::uint64_t> ramTotalBytes;
    std::optional<std::uint32_t> ramSlots;               // 主板内存插槽总数
    std::optional<std::uint64_t> ramMaxCapacityBytes;    // 主板支持的最大内存
    std::vector<StaticRamModule> ramModules;
    // GPU / 盘 / 网卡
    std::vector<StaticGpuInfo> gpus;
    std::vector<StaticDiskInfo> disks;
    std::vector<StaticNicInfo> nics;
    // 电池
    std::vector<StaticBatteryInfo> batteries;
    // 主板
    std::optional<std::string> boardVendor;
    std::optional<std::string> boardName;
    std::optional<std::string> boardVersion;             // 板版本号
    std::optional<std::string> boardFirmwareVendor;      // BIOS/UEFI 厂商
    std::optional<std::string> boardFirmwareVersion;     // BIOS/UEFI 版本
    std::optional<std::string> boardFirmwareDate;        // BIOS 发布日期 "YYYY-MM-DD"
};

// 函数级注释：采集整机静态硬件信息；实现见 HwinfoSystemSampler.cpp（C++23 TU），
// 阻塞微秒~毫秒级（WMI/SMBIOS 查询），适合弹窗打开时一次性调用
SystemStaticInfo GetSystemStaticInfo();