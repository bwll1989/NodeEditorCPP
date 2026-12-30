// ============================================================================
//  license_gate —— display 授权基座实现（零 Qt，licensingclient C ABI 动态加载）
//
//  加载/校验流程与编辑端 src/Common/AppConfig/LicenseClientSdk.cpp 同构
// （去 Qt 化移植）；闭环步骤对齐 SDK 开发人员示例（2026-12-24 owner 定案：
//  网页实现全部流程）。
//
//  【u8Path 铁律】文件路径参数全程 UTF-8 std::string——SDK C ABI 按字节
//  接收（GUI 封装侧 .toUtf8() 同构），本文件对 SDK 一律直传 UTF-8，不落
//  fs::path::string()（Windows 窄串构造按 ACP 解码，中文路径必 mojibake）；
//  filesystem 操作（exists/rename/remove）才经 utf8_to_path 转宽。
// ============================================================================

#include "standalone/license_gate.hpp"

#include "standalone/standalone_api.hpp"  // DISPLAY_VERSION（版本编码同源）
#include "standalone/path_utf8.hpp"       // utf8_to_path（中文路径铁律）
#include "config/IniConfig.hpp"           // ms::config::exeDirectory/documentsDirectory

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
// 非 Windows（Android）：无授权体系——authorized() 恒 true 全放行（见下）。
// 占位类型让下方 Windows 专属全局声明（g_lib 等）在两平台共享同一份代码
// 骨架，不参与任何逻辑（g_loaded 恒 false，import/clear 在入口即拒绝）。
using HMODULE = void*;
#endif

namespace fs = std::filesystem;

namespace media_api {
namespace license_gate {

// ---------------------------------------------------------------------------
// 产品/版本编码（SDK 2026-12-16 铁律：校验时与 .lic 的 productCode/
// editionCode 逐字比对，大小写敏感）。
// 【占位 2026-12-24】display 独立产品码——需在授权平台按此编码创建产品后
// 签发的 .lic 才能通过校验（编辑端用 "mergelink"，display 不共用授权）。
// ---------------------------------------------------------------------------
namespace {
constexpr const char* kProductCode = "mergeplayer";
constexpr const char* kActivationBase = "https://technology.fangte.com/";

// ---- C ABI 函数指针（返回值约定见 3rdParty/.../license_client.h）-----------
using FnText          = int (*)(char*, int);
using FnVerifyToken   = int (*)(const char*, const char*, char*, int);
using FnVerifyLicense = int (*)(const char*, const char*, char*, int);
using FnReadPayload   = int (*)(const char*, char*, int);
using FnSetAppInfo    = int (*)(const char*, const char*);

HMODULE         g_lib          = nullptr;
FnText          g_machine      = nullptr;
FnVerifyToken   g_verify_token = nullptr;
FnVerifyLicense g_verify_lic   = nullptr;
FnReadPayload   g_read_payload = nullptr;
bool            g_loaded       = false;

/// 授权文件候选（校验优先序）：① 数据区导入件（网页导入落盘目标，UAC
/// 安全——网页导入的授权总是立即生效）② exe 旁运维放置件（部署形态兜底）。
std::vector<std::string> licensePathCandidates() {
    std::vector<std::string> paths;
    const std::string docs = ms::config::documentsDirectory();
    if (!docs.empty()) paths.push_back(docs + "/MergePlayer/license.lic");
    const std::string exe = ms::config::exeDirectory();
    if (!exe.empty()) paths.push_back(exe + "/license.lic");
    return paths;
}

/// 导入内容清洗：去 UTF-8 BOM 与首尾空白（.lic 经浏览器/记事本搬运常带
/// 换行尾缀——GUI 侧 cleanToken 同款纪律）。
std::string cleanToken(const std::string& in) {
    size_t start = 0;
    if (in.size() >= 3 && static_cast<unsigned char>(in[0]) == 0xEF &&
        static_cast<unsigned char>(in[1]) == 0xBB &&
        static_cast<unsigned char>(in[2]) == 0xBF) {
        start = 3;  // 平台 token 是 ASCII 文本，BOM 必为搬运噪声
    }
    size_t begin = start, end = in.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(in[start = begin]))) ++begin;
    while (end > start && std::isspace(static_cast<unsigned char>(in[end - 1]))) --end;
    return in.substr(start, end - start);
}

/// .lic 文件校验（路径 UTF-8 直传 SDK；错误缓冲 1KB，SDK 文案原样回传）。
bool verifyLicenseFileUtf8(const std::string& path, std::string& err) {
    if (!g_loaded || !g_verify_lic) return false;
    std::vector<char> errbuf(1024, 0);
    const int rc = g_verify_lic(path.c_str(), nullptr, errbuf.data(),
                                static_cast<int>(errbuf.size()));
    if (rc == 0) return true;
    err = errbuf.data();
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// init —— 加载 SDK + 注入产品/版本编码（启动期一次）
// ---------------------------------------------------------------------------
void init() {
#if defined(_WIN32)
    // 候选：exe 同目录 → 默认 DLL 搜索路径（与 GUI 加载策略同构）
    std::vector<std::string> candidates;
    const std::string exe = ms::config::exeDirectory();
    if (!exe.empty()) candidates.push_back(exe + "/licensingclient.dll");
    candidates.push_back("licensingclient.dll");

    for (const auto& candidate : candidates) {
        // u8Path 铁律：候选路径是 UTF-8（exe 目录可含中文用户名），
        // LoadLibraryW 须走 UTF-16——经 utf8_to_path 统一转宽
        HMODULE lib = ::LoadLibraryW(utf8_to_path(candidate).c_str());
        if (!lib) continue;

        auto resolve = [lib](const char* name) -> void* {
            return reinterpret_cast<void*>(::GetProcAddress(lib, name));
        };
        g_machine      = reinterpret_cast<FnText>(resolve("lc_get_machine_code"));
        g_verify_token = reinterpret_cast<FnVerifyToken>(resolve("lc_verify_token_embedded"));
        g_verify_lic   = reinterpret_cast<FnVerifyLicense>(resolve("lc_verify_license_embedded"));
        // 载荷读取为展示性导出：缺失仅降级"授权信息摘要"展示，不判加载失败
        g_read_payload = reinterpret_cast<FnReadPayload>(resolve("lc_read_license_payload"));

        // 核心导出必须齐全（与 GUI 判据一致）
        if (!g_machine || !g_verify_token || !g_verify_lic) {
            std::fprintf(stderr,
                         "[license] licensingclient.dll missing required exports (%s),"
                         " trying next candidate\n",
                         candidate.c_str());
            std::fflush(stderr);
            ::FreeLibrary(lib);
            continue;
        }

        // 产品/版本编码注入（进程级状态）——必须先于一切校验（SDK 2026-12-16
        // 铁律）；版本编码随 DISPLAY_VERSION 演进，签发 .lic 时 editionCode
        // 必须与运行版本逐字一致。
        const FnSetAppInfo set_app_info =
            reinterpret_cast<FnSetAppInfo>(resolve("lc_set_app_info"));
        if (set_app_info) {
            if (set_app_info(kProductCode, DISPLAY_VERSION) != 0) {
                std::fprintf(stderr,
                             "[license] WARN: lc_set_app_info failed -- verification will"
                             " report missing product info\n");
                std::fflush(stderr);
            }
        } else {
            std::fprintf(stderr,
                         "[license] WARN: licensingclient.dll lacks lc_set_app_info (old SDK)"
                         " -- license checks will fail until the SDK is upgraded\n");
            std::fflush(stderr);
        }

        g_lib = lib;
        g_loaded = true;
        std::printf("[license] licensingclient.dll loaded (%s), product=%s edition=%s\n",
                    candidate.c_str(), kProductCode, DISPLAY_VERSION);
        std::fflush(stdout);
        return;
    }
    // fail-closed：无 DLL = 授权功能整体不可用（恒未授权），但不阻断启动
    std::fprintf(stderr,
                 "[license] WARN: licensingclient.dll not found (expected beside MergePlayer.exe)"
                 " -- MPCDI configuration writes stay locked; playback is unaffected\n");
    std::fflush(stderr);
#else
    std::fprintf(stderr,
                 "[license] non-Windows platform (Android): licensing is not enforced,"
                 " all features authorized by default\n");
    std::fflush(stderr);
#endif
}

bool available() {
#if !defined(_WIN32)
    return true;  // 非 Windows（Android）：无授权体系，授权功能"可用"且全放行
#else
    return g_loaded;
#endif
}

bool authorized() {
#if !defined(_WIN32)
    return true;  // 【Android 定案 2026-12-30】无授权组件——默认全部已授权，
                  // MPCDI 写门禁随之放行；网页授权区显示已授权态
                  //（managed=false 隐藏清除按钮——无授权文件可清）
#else
    if (!g_loaded) return false;  // fail-closed
    for (const auto& path : licensePathCandidates()) {
        std::error_code ec;
        if (!fs::exists(utf8_to_path(path), ec) || ec) continue;
        std::string err;
        if (verifyLicenseFileUtf8(path, err)) return true;
    }
    return false;
#endif
}

std::string machineCode() {
    if (!g_loaded || !g_machine) return {};
    std::vector<char> buf(128, 0);
    const int written = g_machine(buf.data(), static_cast<int>(buf.size()));
    if (written <= 0) return {};
    return std::string(buf.data(), static_cast<size_t>(written));
}

std::string productCode() {
    return kProductCode;
}

std::string activationUrl() {
    const std::string machine = machineCode();
    if (machine.empty()) return {};
    // 开发人员示例同款自拼 URL（默认二维码只编码 m/n/v）
    return std::string(kActivationBase) + "?m=" + machine +
           "&n=" + kProductCode + "&v=" + DISPLAY_VERSION;
}

std::string licenseDataPath() {
    const std::string docs = ms::config::documentsDirectory();
    if (docs.empty()) return {};
    return docs + "/MergePlayer/license.lic";
}

std::string licenseFilePath() {
    for (const auto& path : licensePathCandidates()) {
        std::error_code ec;
        if (fs::exists(utf8_to_path(path), ec) && !ec) return path;
    }
    return {};
}

std::string payloadJson() {
    if (!g_loaded || !g_read_payload) return {};
    const std::string path = licenseFilePath();
    if (path.empty()) return {};
    std::vector<char> buf(8192, 0);
    const int written = g_read_payload(path.c_str(),
                                       buf.data(), static_cast<int>(buf.size()));
    if (written <= 0) return {};
    return std::string(buf.data(), static_cast<size_t>(written));
}

bool importContent(const std::string& content, std::string& err) {
    err.clear();
    if (!g_loaded || !g_verify_token || !g_verify_lic) {
        err = "licensingclient.dll unavailable on this machine";
        return false;
    }
    const std::string token = cleanToken(content);
    if (token.empty()) {
        err = "license content is empty";
        return false;
    }

    // 第 1 步（示例第 5 步前半）：token 验签预检——机器码绑定 + 产品/版本
    // 逐字比对 + 有效期都在这一步；失败即拒绝，不落任何文件。
    {
        char sdk_err[1024] = {};
        const int rc = g_verify_token(token.c_str(), nullptr, sdk_err, sizeof(sdk_err));
        if (rc != 0) {
            err = sdk_err;
            std::fprintf(stderr, "[license] import rejected at token verify (rc=%d): %s\n",
                         rc, sdk_err);
            std::fflush(stderr);
            return false;
        }
    }

    // 第 2 步：临时文件 → rename 原子落盘（写入目标恒为数据区——exe 旁
    // Program Files 形态 UAC 不可写；数据区不存在时无导入目标）。
    const std::string data_path = licenseDataPath();
    if (data_path.empty()) {
        err = "Documents directory unavailable; cannot store the license file";
        return false;
    }
    const fs::path final_path = utf8_to_path(data_path);
    const fs::path temp_path = final_path.parent_path() /
                               (final_path.filename().string() + ".tmp");
    {
        std::error_code ec;
        fs::create_directories(final_path.parent_path(), ec);
        if (ec) {
            err = "cannot create the license directory: " + ec.message();
            return false;
        }
        std::ofstream ofs(temp_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            err = "cannot write the temporary license file (permission?)";
            return false;
        }
        ofs.write(token.data(), static_cast<std::streamsize>(token.size()));
        ofs.close();
        if (!ofs) {
            err = "writing the temporary license file failed";
            return false;
        }
    }
    std::error_code rec;
    fs::rename(temp_path, final_path, rec);  // MSVC：MoveFileExW REPLACE_EXISTING——同卷原子
    if (rec) {
        err = "license file rename failed: " + rec.message();
        std::error_code rm;
        fs::remove(temp_path, rm);  // 清理现场（尽力）
        return false;
    }

    // 第 3 步（示例第 5 步后半）：落盘后整文件回验——与后续启动校验同路径。
    if (!verifyLicenseFileUtf8(data_path, err)) {
        std::fprintf(stderr, "[license] import post-write verification failed: %s\n",
                     err.c_str());
        std::fflush(stderr);
        return false;
    }
    std::printf("[license] license imported and verified -> %s\n", data_path.c_str());
    std::fflush(stdout);
    return true;
}

bool clearLicense(std::string& err) {
    const std::string data_path = licenseDataPath();
    if (data_path.empty()) {
        err = "no writable license location (Documents unavailable)";
        return false;
    }
    std::error_code ec;
    const bool removed = fs::remove(utf8_to_path(data_path), ec);
    if (ec) {
        err = "cannot delete the license file: " + ec.message();
        return false;
    }
    if (!removed) {
        err = "no license file at the import path";
        return false;
    }
    std::printf("[license] license file cleared (%s)\n", data_path.c_str());
    std::fflush(stdout);
    return true;
}

}  // namespace license_gate
}  // namespace media_api
