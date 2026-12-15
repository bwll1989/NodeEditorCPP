//
// Created by Codex on 2026/12/15.
//
// hwinfo v2 桥接实现（C++23 编译单元，见 CMakeLists 的
// set_source_files_properties；对外只暴露 C++20 头 HwinfoSystemSampler.hpp）
//
// 采集内容与后端：
//   - CPU  利用率：hwinfo::CpuSampler（静态实例 → sample() 返回区间均值）
//   - 内存：hwinfo::memory_usage()（瞬时值；已用 = total - available）
//   - GPU 状态：hwinfo::GpuSampler（首块 GPU；Windows 走性能计数器，
//     NVML/ADLX 等厂商库若存在则按需加载，均失败则字段为空）

#include "Common/Devices/ResourceMonitor/HwinfoSystemSampler.hpp"

#include <hwinfo/monitoring.h>
#include <hwinfo/os.h>
#include <hwinfo/cpu.h>
#include <hwinfo/ram.h>
#include <hwinfo/gpu.h>
#include <hwinfo/disk.h>
#include <hwinfo/network.h>
#include <hwinfo/mainboard.h>
#include <hwinfo/battery.h>
#include <hwinfo/virtualization.h>

#include <algorithm>
#include <filesystem>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

// 函数级注释：采样整机资源；调用方需以低频（≥500ms）周期调用，
// CpuSampler/GpuSampler 内部以上一次调用为基线计算区间均值
SystemResourceSnapshot SampleSystemResources() {
    SystemResourceSnapshot snap;

    // ---- CPU：静态采样器持有基线，sample() 即"自上次调用"的平均利用率 ----
    static hwinfo::CpuSampler cpuSampler;
    if (auto load = cpuSampler.sample()) {
        snap.cpuLoad = load->total;
    }

    // ---- 内存：瞬时用量 ----
    if (auto mem = hwinfo::memory_usage()) {
        snap.memTotalBytes = mem->total.value;
        // available 可能瞬时大于 total（页缓存口径差异），钳到 0 防下溢
        snap.memUsedBytes = mem->available.value < mem->total.value
                                ? mem->total.value - mem->available.value
                                : 0;
    }

    // ---- GPU：首块 GPU 常驻采样器（枚举一次；失败保持空 optional）----
    static std::optional<hwinfo::GpuSampler> gpuSampler;
    static bool gpuEnumerated = false;
    if (!gpuEnumerated) {
        gpuEnumerated = true;
        if (auto gpus = hwinfo::gpus(); gpus && !gpus->empty()) {
            gpuSampler.emplace((*gpus)[0]);
        }
    }
    if (gpuSampler) {
        if (auto status = gpuSampler->sample()) {
            snap.gpuUtilization = status->utilization;
            if (status->memory_used) {
                snap.gpuMemUsedBytes = status->memory_used->value;
            }
            if (status->memory_total) {
                snap.gpuMemTotalBytes = status->memory_total->value;
            }
        }
    }

    return snap;
}

namespace {
// 函数级注释：Hertz → MHz（hwinfo quantity 基值单位为 Hz）
std::uint32_t hzToMHz(std::uint64_t hz) {
    return static_cast<std::uint32_t>(hz / 1'000'000);
}

// 函数级注释：微瓦 → 瓦
std::uint32_t uWToW(std::uint64_t uw) {
    return static_cast<std::uint32_t>(uw / 1'000'000);
}

// 函数级注释：微瓦时 → 瓦时
double uWhToWh(std::uint64_t uwh) {
    return static_cast<double>(uwh) / 1'000'000.0;
}
}  // namespace

// 函数级注释：采集整机静态硬件信息（OS/CPU/RAM/GPU/盘/网卡/电池/主板/虚拟化）。
// 全部字段"尽力而为"：平台未提供的保持默认值/空，调用方自行回退。
SystemStaticInfo GetSystemStaticInfo() {
    SystemStaticInfo info;

    // ---- OS（含内核/位数/虚拟化层）----
    if (auto os = hwinfo::os()) {
        info.osName = os->name;
        info.osVersion = os->version;
        info.osArchitecture = os->architecture;
        if (os->build) {
            info.osBuild = *os->build;
        }
        if (!os->marketing_name.empty()) {
            info.osMarketingName = os->marketing_name;
        }
        if (!os->kernel.empty()) {
            info.osKernel = os->kernel;
        }
        if (os->bits > 0) {
            info.osBits = os->bits;
        }
    }
    if (auto virt = hwinfo::virtualization()) {
        if (virt->vm) {
            info.hypervisor = std::string(hwinfo::to_string(virt->vm->hypervisor));
        }
        if (virt->container) {
            std::string cont = std::string(hwinfo::to_string(virt->container->runtime));
            if (virt->container->kubernetes) {
                cont += " (Kubernetes)";
            }
            info.hypervisor = info.hypervisor ? *info.hypervisor + " + " + cont : cont;
        }
    }

    // ---- CPU（首颗 socket；缓存/频率取首核口径，混合核按类型分桶计数）----
    if (auto cpus = hwinfo::cpus(); cpus && !cpus->empty()) {
        const auto& cpu = (*cpus)[0];
        info.cpu.vendor = cpu.vendor;
        info.cpu.model = cpu.model;
        info.cpu.physicalCores = cpu.physical_cores;
        info.cpu.logicalCores = cpu.logical_cores;
        info.cpu.hybrid = cpu.is_hybrid();
        for (const auto& core : cpu.cores) {
            if (core.type == hwinfo::CoreType::performance) {
                ++info.cpu.performanceCores;
            } else if (core.type == hwinfo::CoreType::efficiency) {
                ++info.cpu.efficiencyCores;
            }
            if (core.cache.l2) {
                info.cpu.l2CacheKiB = std::max<std::uint32_t>(
                    info.cpu.l2CacheKiB, static_cast<std::uint32_t>(core.cache.l2->value / 1024));
            }
            if (core.cache.l3) {
                info.cpu.l3CacheKiB = std::max<std::uint32_t>(
                    info.cpu.l3CacheKiB, static_cast<std::uint32_t>(core.cache.l3->value / 1024));
            }
            if (core.base_frequency) {
                const auto mhz = hzToMHz(core.base_frequency->value);
                if (!info.cpu.baseFrequencyMHz || mhz > *info.cpu.baseFrequencyMHz) {
                    info.cpu.baseFrequencyMHz = mhz;
                }
            }
            if (core.max_frequency) {
                const auto mhz = hzToMHz(core.max_frequency->value);
                if (!info.cpu.maxFrequencyMHz || mhz > *info.cpu.maxFrequencyMHz) {
                    info.cpu.maxFrequencyMHz = mhz;
                }
            }
        }
        if (cpu.tdp) {
            info.cpu.tdpWatts = uWToW(cpu.tdp->value);
        }
        // 关键指令集摘要（按重要性排序，存在才列）
        static constexpr std::string_view kKeyFlags[] = {
            "avx512f", "avx512", "avx2", "avx", "sse4_2", "aes", "neon", "sve", "sme"};
        for (const auto& key : kKeyFlags) {
            for (const auto& flag : cpu.flags) {
                if (flag == key) {
                    info.cpu.keyFlags.emplace_back(flag);
                }
            }
        }
    }

    // ---- RAM（总量 + 插槽/最大容量 + SMBIOS 内存条）----
    if (auto mem = hwinfo::memory()) {
        info.ramTotalBytes = mem->total.value;
        if (mem->slots) {
            info.ramSlots = *mem->slots;
        }
        if (mem->max_capacity) {
            info.ramMaxCapacityBytes = mem->max_capacity->value;
        }
        if (mem->modules) {
            for (const auto& m : *mem->modules) {
                StaticRamModule out;
                if (m.vendor && !m.vendor->empty()) {
                    out.vendor = *m.vendor;
                }
                if (m.type && !m.type->empty()) {
                    out.type = *m.type;
                }
                if (m.size) {
                    out.sizeBytes = m.size->value;
                }
                if (m.frequency) {
                    out.frequencyMHz = hzToMHz(m.frequency->value);
                }
                switch (m.form_factor) {
                    case hwinfo::MemoryFormFactor::dimm:
                        out.formFactor = "DIMM";
                        break;
                    case hwinfo::MemoryFormFactor::sodimm:
                        out.formFactor = "SODIMM";
                        break;
                    case hwinfo::MemoryFormFactor::camm:
                        out.formFactor = "CAMM";
                        break;
                    case hwinfo::MemoryFormFactor::soldered:
                        out.formFactor = "soldered";
                        break;
                    default:
                        break;
                }
                if (m.name && !m.name->empty()) {
                    out.position = *m.name;
                } else if (m.bank && !m.bank->empty()) {
                    out.position = *m.bank;
                }
                info.ramModules.push_back(std::move(out));
            }
        }
    }

    // ---- GPU（全部适配器；后端字段按驱动可用性尽力填充）----
    if (auto gpus = hwinfo::gpus()) {
        for (const auto& g : *gpus) {
            StaticGpuInfo out;
            out.vendor = g.vendor;
            out.name = g.name;
            switch (g.type) {
                case hwinfo::GpuType::integrated:
                    out.type = 1;
                    break;
                case hwinfo::GpuType::discrete:
                    out.type = 2;
                    break;
                case hwinfo::GpuType::virtualized:
                    out.type = 3;
                    break;
                default:
                    out.type = 0;
                    break;
            }
            if (g.driver_version && !g.driver_version->empty()) {
                out.driverVersion = *g.driver_version;
            }
            if (g.dedicated_memory) {
                out.dedicatedMemoryBytes = g.dedicated_memory->value;
            }
            if (g.shared_memory) {
                out.sharedMemoryBytes = g.shared_memory->value;
            }
            if (g.pci && g.pci->address && !g.pci->address->empty()) {
                out.pciAddress = *g.pci->address;
                if (g.pci->max_link) {
                    out.pcieGen = g.pci->max_link->generation;
                    out.pcieWidth = g.pci->max_link->width;
                }
            }
            if (g.architecture && !g.architecture->empty()) {
                out.architecture = *g.architecture;
            }
            if (g.compute_units) {
                out.computeUnits = *g.compute_units;
            }
            if (g.cores) {
                out.cores = *g.cores;
            }
            if (g.compute_capability && !g.compute_capability->empty()) {
                out.computeCapability = *g.compute_capability;
            }
            if (g.vbios_version && !g.vbios_version->empty()) {
                out.vbiosVersion = *g.vbios_version;
            }
            if (g.memory_type && !g.memory_type->empty()) {
                out.memoryType = *g.memory_type;
            }
            if (g.memory_bus_width) {
                out.memoryBusWidthBits = *g.memory_bus_width;
            }
            if (g.l2_cache) {
                out.l2CacheBytes = g.l2_cache->value;
            }
            if (g.max_frequency) {
                out.maxFrequencyMHz = hzToMHz(g.max_frequency->value);
            }
            // 计算 API 列表（CUDA/Level Zero/OpenCL…）
            for (const auto& api : g.compute_apis) {
                if (out.computeApis) {
                    *out.computeApis += " / " + api.name + " " + api.version;
                } else {
                    out.computeApis = api.name + " " + api.version;
                }
            }
            info.gpus.push_back(std::move(out));
        }
    }

    // ---- 物理盘 + 挂载点容量 ----
    if (auto disks = hwinfo::disks()) {
        for (const auto& d : *disks) {
            StaticDiskInfo out;
            if (d.model && d.vendor && !d.vendor->empty() && !d.model->empty()) {
                out.model = *d.vendor + " " + *d.model;
            } else if (d.model && !d.model->empty()) {
                out.model = *d.model;
            } else if (d.vendor) {
                out.model = *d.vendor;
            }
            out.bus = std::string(hwinfo::to_string(d.bus));
            if (d.serial_number && !d.serial_number->empty()) {
                out.serialNumber = *d.serial_number;
            }
            out.sizeBytes = d.size.value;
            for (const auto& mp : d.mount_points) {
                StaticMountInfo mi;
                mi.path = mp.path.string();
                if (mp.filesystem && !mp.filesystem->empty()) {
                    mi.filesystem = *mp.filesystem;
                }
                std::error_code ec;
                const auto sp = std::filesystem::space(mp.path, ec);
                if (!ec) {
                    mi.totalBytes = sp.capacity;
                    mi.freeBytes = sp.free;
                }
                out.mounts.push_back(std::move(mi));
            }
            info.disks.push_back(std::move(out));
        }
    }

    // ---- 网卡（过滤环回）----
    if (auto nics = hwinfo::network_interfaces()) {
        for (const auto& n : *nics) {
            if (n.is_loopback) {
                continue;
            }
            StaticNicInfo out;
            out.name = n.name;
            if (n.description && !n.description->empty()) {
                out.description = *n.description;
            }
            if (n.mac && !n.mac->empty()) {
                out.mac = *n.mac;
            }
            out.ipv4 = n.ipv4;
            out.ipv6 = n.ipv6;
            out.up = n.is_up;
            info.nics.push_back(std::move(out));
        }
    }

    // ---- 电池（笔记本；桌面机为空向量）----
    if (auto batteries = hwinfo::batteries()) {
        // WMI 对同一块物理电池常返回多行（Win32_Battery 重复行/多路径枚举），
        // 且各行字段完整度不同（未提权时 ACPI 路径的厂商/序列号常为空）。
        // 因此不能用"全字段拼接 key"去重，否则同一电池会因字段缺失被判为不同而重复显示。
        // 这里按"非空字段一致即视为同一块电池"合并，并把缺失字段从重复行补齐。
        auto emptyOrSameText = [](const std::optional<std::string>& a,
                                  const std::optional<std::string>& b) {
            if (!a || a->empty() || !b || b->empty()) {
                return true;
            }
            return *a == *b;
        };
        auto emptyOrCloseEnergy = [](const std::optional<hwinfo::Energy>& a,
                                     const std::optional<hwinfo::Energy>& b) {
            if (!a || a->value == 0 || !b || b->value == 0) {
                return true;
            }
            // 5% 容差：不同 WMI 路径报告的容量可能有微小偏差
            const double diff = std::abs(static_cast<double>(a->value) - static_cast<double>(b->value));
            return diff <= static_cast<double>(std::max(a->value, b->value)) * 0.05;
        };
        std::vector<hwinfo::Battery> mergedSources;
        for (const auto& b : *batteries) {
            std::size_t match = mergedSources.size();
            for (std::size_t i = 0; i < mergedSources.size(); ++i) {
                const auto& m = mergedSources[i];
                if (emptyOrSameText(m.vendor, b.vendor) &&
                    emptyOrSameText(m.model, b.model) &&
                    emptyOrSameText(m.serial_number, b.serial_number) &&
                    emptyOrSameText(m.technology, b.technology) &&
                    emptyOrCloseEnergy(m.design_capacity, b.design_capacity) &&
                    emptyOrCloseEnergy(m.full_charge_capacity, b.full_charge_capacity)) {
                    match = i;
                    break;
                }
            }
            if (match < mergedSources.size()) {
                // 同一块电池的重复行：仅用重复行的非空字段补全已有条目，不新增
                auto& m = mergedSources[match];
                if ((!m.vendor || m.vendor->empty()) && b.vendor) m.vendor = b.vendor;
                if ((!m.model || m.model->empty()) && b.model) m.model = b.model;
                if ((!m.serial_number || m.serial_number->empty()) && b.serial_number) m.serial_number = b.serial_number;
                if ((!m.technology || m.technology->empty()) && b.technology) m.technology = b.technology;
                if ((!m.design_capacity || m.design_capacity->value == 0) && b.design_capacity) m.design_capacity = b.design_capacity;
                if ((!m.full_charge_capacity || m.full_charge_capacity->value == 0) && b.full_charge_capacity) m.full_charge_capacity = b.full_charge_capacity;
                continue;
            }
            mergedSources.push_back(b);
        }
        for (const auto& b : mergedSources) {
            StaticBatteryInfo out;
            if (b.vendor && !b.vendor->empty()) {
                out.vendor = *b.vendor;
            }
            if (b.model && !b.model->empty()) {
                out.model = *b.model;
            }
            if (b.technology && !b.technology->empty()) {
                out.technology = *b.technology;
            }
            if (b.design_capacity) {
                out.designCapacityWh = uWhToWh(b.design_capacity->value);
            }
            if (b.full_charge_capacity) {
                out.fullChargeWh = uWhToWh(b.full_charge_capacity->value);
            }
            if (auto status = hwinfo::battery_status(b.index)) {
                if (status->charge) {
                    out.chargePercent = *status->charge * 100.0;
                }
                out.state = std::string(hwinfo::to_string(status->state));
            }
            info.batteries.push_back(std::move(out));
        }
    }

    // ---- 主板（BIOS/UEFI）----
    if (auto board = hwinfo::mainboard()) {
        if (board->vendor && !board->vendor->empty()) {
            info.boardVendor = *board->vendor;
        }
        if (board->name && !board->name->empty()) {
            info.boardName = *board->name;
        }
        if (board->version && !board->version->empty()) {
            info.boardVersion = *board->version;
        }
        if (board->firmware_vendor && !board->firmware_vendor->empty()) {
            info.boardFirmwareVendor = *board->firmware_vendor;
        }
        if (board->firmware_version && !board->firmware_version->empty()) {
            info.boardFirmwareVersion = *board->firmware_version;
        }
        if (board->firmware_date) {
            const auto& d = *board->firmware_date;
            info.boardFirmwareDate = std::format("{:%Y-%m-%d}", d);
        }
    }

    return info;
}
