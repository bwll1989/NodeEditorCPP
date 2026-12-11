// ============================================================================
//  CrashDump.cpp —— Windows 崩溃现场捕获实现（见头文件说明）
//
//  设计要点：
//    * MiniDumpWriteDump 进程内动态加载（dbghelp.dll 随系统必有，静态
//      链接 dbghelp.lib 亦可，但动态加载让本 TU 在无调试环境时零负担）；
//    * dump 类型 MiniDumpNormal（线程栈 + 异常上下文 + 模块表）：定位
//      "哪一帧崩了"足够；带数据段体积暴涨反而拖慢崩溃瞬间；
//    * 过滤器返回 EXCEPTION_CONTINUE_SEARCH——写完 dump 后系统 WER
//      对话框照常出现（用户看到"程序已停止工作"属预期）；
//    * 过滤器内只用 Win32 API（CRT/C++ 运行时可能已损坏）+ stderr 单次
//      打印（fprintf 本身不再分配大块内存，可接受）。
// ============================================================================
#include "CrashDump.hpp"

#include <cstdio>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>

#include <atomic>
#include <csignal>
#include <cstdarg>
#include <crtdbg.h> // _set_invalid_parameter_handler / _set_purecall_handler
#include <exception>
#include <cstdlib>

namespace {

// ---------------------------------------------------------------------------
// 【2026-12-07 证据合并】一次崩溃只写一份文本+dmp（terminate→abort 会链式
// 触发 SIGABRT handler；SEH/terminate/SIGABRT 三钩子串行时后者跳过）
// ---------------------------------------------------------------------------
std::atomic<bool> g_captured{false};

/// invalid_parameter / purecall handler 留下的原因留言（SIGABRT 写证据时并入）
char g_pending_reason[512] = {0};

// ---------------------------------------------------------------------------
// 文本证据：crash-<时间戳>.txt（致命原因 + 调用栈 module!RVA）+ stderr。
// 只用 Win32 文件 API + 静态缓冲（崩溃路径不碰堆，磁盘满时小文件仍可写）。
// ---------------------------------------------------------------------------
void logBacktraceText(char* buf, size_t cap, size_t& off) {
    void* frames[64] = {};
    // 跳过前 3 帧（本函数/包装层/handler 自身——栈顶是证据写入者）
    const USHORT n = ::CaptureStackBackTrace(3, 64, frames, nullptr);
    auto put = [&](const char* s) {
        while (*s && off < cap - 1) buf[off++] = *s++;
    };
    put("backtrace (module!RVA——用同版本 exe/pdb 对照偏移定位函数):\n");
    for (USHORT i = 0; i < n; ++i) {
        put("  #");
        char num[16];
        std::snprintf(num, sizeof(num), "%u ", static_cast<unsigned>(i));
        put(num);
        HMODULE mod = nullptr;
        char mline[512];
        if (::GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(frames[i]), &mod) &&
            mod != nullptr) {
            wchar_t mpath[MAX_PATH] = {};
            if (::GetModuleFileNameW(mod, mpath, MAX_PATH) > 0) {
                // 只取文件名（路径太长挤爆缓冲）
                const wchar_t* slash = mpath;
                for (const wchar_t* p = mpath; *p; ++p)
                    if (*p == L'\\' || *p == L'/') slash = p + 1;
                char mname[192] = {};
                const int mn = ::WideCharToMultiByte(
                    CP_ACP, 0, slash, -1, mname, sizeof(mname), nullptr, nullptr);
                const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
                std::snprintf(mline, sizeof(mline), "%s!%llx", mname,
                              static_cast<unsigned long long>(
                                  reinterpret_cast<uintptr_t>(frames[i]) - base));
                put(mline);
            } else {
                put("?");
            }
        } else {
            std::snprintf(mline, sizeof(mline), "%llx",
                          static_cast<unsigned long long>(
                              reinterpret_cast<uintptr_t>(frames[i])));
            put(mline);
        }
        put("\n");
    }
}

/// kind/detail 同前；tag = 文件名变体（如 L"veh" → crash-veh-<时间戳>.txt），
/// nullptr = 默认名。不同拦截点用不同 tag，证据互不覆盖。
void writeTextEvidence(const char* kind, const char* detail,
                       const wchar_t* tag = nullptr) {
    static char buf[8192];
    size_t off = 0;
    auto put = [&](const char* s) {
        while (*s && off < sizeof(buf) - 1) buf[off++] = *s++;
    };
    SYSTEMTIME st = {};
    ::GetLocalTime(&st);
    std::snprintf(buf + off, sizeof(buf) - off,
                  "[%04u-%02u-%02u %02u:%02u:%02u] pid=%lu tid=%lu\n"
                  "kind: %s\ndetail: %s\n",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                  st.wSecond, ::GetCurrentProcessId(), ::GetCurrentThreadId(),
                  kind, detail ? detail : "");
    off = std::strlen(buf);
    if (g_pending_reason[0]) {
        put("pending-reason: ");
        put(g_pending_reason);
        put("\n");
        g_pending_reason[0] = 0;
    }
    logBacktraceText(buf, sizeof(buf), off);
    buf[off] = '\0';

    // ---- 落盘：exe 旁 crash 子目录（与 dmp 同位）----
    wchar_t exe_path[MAX_PATH] = {};
    ::GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::wstring dir(exe_path);
    const size_t slash = dir.find_last_of(L"\\/");
    std::wstring dirpath =
        (slash == std::wstring::npos) ? L"." : dir.substr(0, slash);
    const size_t exeDirLen = dirpath.size();
    dirpath += L"\\crash";
    ::CreateDirectoryW(dirpath.c_str(), nullptr);
    if (::GetFileAttributesW(dirpath.c_str()) == INVALID_FILE_ATTRIBUTES)
        dirpath.resize(exeDirLen); // 目录没建成 → 平铺回退
    wchar_t path[MAX_PATH] = {};
    if (tag && tag[0])
        ::swprintf(path, MAX_PATH,
                   L"%s\\crash-%ls-%04u%02u%02u-%02u%02u%02u.txt",
                   dirpath.c_str(), tag, st.wYear, st.wMonth, st.wDay,
                   st.wHour, st.wMinute, st.wSecond);
    else
        ::swprintf(path, MAX_PATH, L"%s\\crash-%04u%02u%02u-%02u%02u%02u.txt",
                   dirpath.c_str(), st.wYear, st.wMonth, st.wDay, st.wHour,
                   st.wMinute, st.wSecond);
    HANDLE f = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        ::WriteFile(f, buf, static_cast<DWORD>(off), &written, nullptr);
        ::CloseHandle(f);
    }
    std::fprintf(stderr,
                 "\n[crash] %s\n%s\nevidence: %ls\n", kind,
                 detail ? detail : "", path);
    std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// 小型转储（原 crashDumpFilter 主体——dmp 失败不影响文本证据）
// ---------------------------------------------------------------------------
void writeMinidump(EXCEPTION_POINTERS* pep) {
    using MiniDumpWriteDump_t = BOOL(WINAPI*)(
        HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
        CONST PMINIDUMP_EXCEPTION_INFORMATION,
        CONST PMINIDUMP_USER_STREAM_INFORMATION,
        CONST PMINIDUMP_CALLBACK_INFORMATION);
    HMODULE dbg = ::GetModuleHandleW(L"dbghelp.dll");
    if (!dbg) dbg = ::LoadLibraryW(L"dbghelp.dll");
    if (!dbg) return;
    auto dump = reinterpret_cast<MiniDumpWriteDump_t>(
        reinterpret_cast<void*>(::GetProcAddress(dbg, "MiniDumpWriteDump")));
    if (!dump) return;

    wchar_t exe_path[MAX_PATH] = {};
    ::GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::wstring dir(exe_path);
    const size_t slash = dir.find_last_of(L"\\/");
    std::wstring dirpath =
        (slash == std::wstring::npos) ? L"." : dir.substr(0, slash);
    const size_t exeDirLen = dirpath.size();
    dirpath += L"\\crash";
    ::CreateDirectoryW(dirpath.c_str(), nullptr);
    if (::GetFileAttributesW(dirpath.c_str()) == INVALID_FILE_ATTRIBUTES)
        dirpath.resize(exeDirLen);
    SYSTEMTIME st = {};
    ::GetLocalTime(&st);
    wchar_t path[MAX_PATH] = {};
    ::swprintf(path, MAX_PATH, L"%s\\crash-%04u%02u%02u-%02u%02u%02u.dmp",
               dirpath.c_str(), st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond);
    HANDLE f = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION mei = {};
    mei.ThreadId          = ::GetCurrentThreadId();
    mei.ExceptionPointers = pep;
    mei.ClientPointers    = FALSE;
    dump(::GetCurrentProcess(), ::GetCurrentProcessId(), f, MiniDumpNormal,
         pep ? &mei : nullptr, nullptr, nullptr);
    ::CloseHandle(f);
}

// ---------------------------------------------------------------------------
// 统一入口：写文本 + dmp（g_captured 合并——terminate→abort 链只写一次）
// ---------------------------------------------------------------------------
void captureAbortEvidence(const char* kind, const char* detail,
                          EXCEPTION_POINTERS* pep) {
    bool expect = false;
    if (!g_captured.compare_exchange_strong(expect, true)) return;
    writeTextEvidence(kind, detail);
    writeMinidump(pep);
}

LONG WINAPI crashDumpFilter(EXCEPTION_POINTERS* pep) {
    char code[64] = {};
    if (pep && pep->ExceptionRecord)
        std::snprintf(code, sizeof(code), "code=0x%08lX addr=%p",
                      pep->ExceptionRecord->ExceptionCode,
                      pep->ExceptionRecord->ExceptionAddress);
    captureAbortEvidence("unhandled-exception (SEH)", code, pep);
    return EXCEPTION_CONTINUE_SEARCH; // 交还系统（WER 对话框照常出现）
}

// ---------------------------------------------------------------------------
// VEH 兜底（2026-12-07 第二道 SEH 保险）：SetUnhandledExceptionFilter 是
// 单槽"覆盖"语义——CEF/crashpad 在事件循环开始后惰性初始化（首次创建
// web 视图）时仍会抢注，我们的过滤器再挂得晚也会被顶掉（10:33 c0000005
// 三次零证据实证）。AddVectoredExceptionHandler 挂 VEH 链表头（first=1
// ——最后注册者最先跑），**任何后装过滤器都覆盖不掉**，异常第一遍分发
// 时我们必然先于一切第三方 handler 看到。
//
// 误报控制：VEH 对"会被内部 __except 接住的" first-chance 异常也会调用
// （C++ throw = 0xE06D7368、断点 0x80000003 等先过滤；硬件类 AV/栈溢出
// 若真被接住属罕见探针行为）——再加 60s 节流 + 进程最多 5 份，防刷盘。
// 只写文本（栈 + 异常码）不写 dmp：SOV 场景栈已枯竭，MiniDumpWriteDump
// 深栈调用自身再崩；文本浅栈静态缓冲足够定位（module!RVA）。
// ---------------------------------------------------------------------------
std::atomic<unsigned> g_veh_count{0};

LONG WINAPI vehBreadcrumb(PEXCEPTION_POINTERS pep) {
    if (pep == nullptr || pep->ExceptionRecord == nullptr)
        return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = pep->ExceptionRecord->ExceptionCode;
    // 只关心硬件类致命异常（AV/SOV/非法指令/除零）——C++ 异常（MSVC
    // 0xE06D7368）、断点/单步、调试打印等正常控制流一律放行
    if (code != EXCEPTION_ACCESS_VIOLATION &&
        code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_PRIV_INSTRUCTION &&
        code != EXCEPTION_IN_PAGE_ERROR) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // 节流：60s 内只写一份 + 进程生命周期上限 5 份（防内部探针型 AV 刷盘）
    static std::atomic<DWORD> last_tick{0};
    const DWORD now = ::GetTickCount();
    DWORD prev = last_tick.load(std::memory_order_relaxed);
    if (now - prev < 60'000 ||
        !last_tick.compare_exchange_strong(prev, now)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (g_veh_count.fetch_add(1, std::memory_order_relaxed) >= 5)
        return EXCEPTION_CONTINUE_SEARCH;

    char info[96] = {};
    std::snprintf(info, sizeof(info),
                  "code=0x%08lX addr=%p (first-chance -- if SEH evidence follows"
                  "that one takes precedence)",
                  static_cast<unsigned long>(code),
                  pep->ExceptionRecord->ExceptionAddress);
    writeTextEvidence("veh-first-chance", info, L"veh");
    return EXCEPTION_CONTINUE_SEARCH; // 永不吞异常——只留证
}

// ---------------------------------------------------------------------------
// abort 家族拦截（2026-12-07）：qFatal/CRT invalid_parameter/purecall 在
// MSVC 上直呼 __fastfail(FAST_FAIL_FATAL_APP_EXIT)=c0000409 data=7，
// 绕过 std::terminate 与 SEH——这仨 handler 是仅存的拦截点
// ---------------------------------------------------------------------------

/// CRT 参数非法（release 版无位置信息——原因留言后走 abort→SIGABRT）
void __cdecl invalidParamHandler(const wchar_t*, const wchar_t*,
                                 const wchar_t*, unsigned int, uintptr_t) {
    std::snprintf(g_pending_reason, sizeof(g_pending_reason),
                  "CRT invalid_parameter（release 无位置信息）");
    std::abort(); // 语义不变（原默认也 abort）——仅先留证据
}

/// 纯虚调用（析构竞态高发形态）
void __cdecl pureCallHandler() {
    std::snprintf(g_pending_reason, sizeof(g_pending_reason),
                  "pure virtual function call (R6025)——典型析构竞态");
    std::abort();
}

/// abort() 首站（MSVC abort 先 raise(SIGABRT)——这里拿最后的机会写证据）
void sigabrtHandler(int) {
    captureAbortEvidence("abort()",
                         g_pending_reason[0] ? g_pending_reason
                                             : "（无前置原因——qAbort/assert 类）",
                         nullptr);
    // 返回后 abort 继续 → __fastfail(7)（证据已落盘）
}

} // namespace

void captureFatalMessage(const char* utf8_text) {
    captureAbortEvidence("fatal-message", utf8_text, nullptr);
}

void installCrashDump() {
    // 【一次性初装】terminate/SIGABRT/invalid_parameter/purecall 四钩子
    // （这些没有"被后装覆盖"问题——进程级单槽但无人抢）。
    static const bool installed = [] {
        // 【预加载 dbghelp 2026-11-16】崩溃过滤器内只做 GetModuleHandle
        // ——崩溃发生在 loader lock 内时 LoadLibrary 死锁、堆损坏时加载
        // 易失败；正常期预载（不释放，进程存活期持有）把风险移出崩溃路径。
        ::LoadLibraryW(L"dbghelp.dll");
        std::set_terminate([] {
            char what[512] = "（无活动异常——直呼 abort/断言类）";
            try {
                if (auto ep = std::current_exception())
                    std::rethrow_exception(ep);
            } catch (const std::exception& e) {
                std::snprintf(what, sizeof(what),
                              "uncaught exception: %s", e.what());
            } catch (...) {
                std::snprintf(what, sizeof(what),
                              "uncaught exception: 非标准类型");
            }
            captureAbortEvidence("std::terminate", what, nullptr);
            std::abort(); // → SIGABRT handler（已合并，不再重复写）→ fastfail
        });
        // 【2026-12-07 abort 家族】SIGABRT / CRT invalid_parameter / purecall
        ::signal(SIGABRT, &sigabrtHandler);
        _set_invalid_parameter_handler(&invalidParamHandler);
        _set_purecall_handler(&pureCallHandler);
        // 【2026-12-07 VEH 兜底】SEH 过滤器单槽可被 CEF/crashpad 抢注
        // （10:33 c0000005 三次零证据实证）——VEH 链表头不可被覆盖，
        // 硬件类异常的最后留证点。详见 vehBreadcrumb 注释。
        ::AddVectoredExceptionHandler(1, &vehBreadcrumb);
        return true;
    }();
    (void)installed;
    // 【SEH 过滤器每次重挂 2026-12-07】SetUnhandledExceptionFilter 语义 =
    // 覆盖——CEF/crashpad 等在启动后期会抢注自己的过滤器（08:35 那次
    // c0000005 零 dmp 实证：我们的首装被覆盖）。本函数在 main 早期与
    // 事件循环前各调一次，后者保证我们的过滤器是最终生效者。
    ::SetUnhandledExceptionFilter(&crashDumpFilter);
}

void setCrashDumpDir(const char*) {} // Windows dump 落 exe 旁；目录注入不用

#elif defined(__ANDROID__)
// ============================================================================
//  Android 信号捕获（2026-11-24 Pura X 真机联调）
//
//  背景：卓易通/鸿蒙容器内无法用宿主 hdc 读容器 logcat/tombstone——崩溃
//  证据必须"自带降落伞"：
//    * handler 写 <dir>/web/last_crash.txt（display 自身 HTTP 静态根，
//      浏览器 http://<IP>:8995/last_crash.txt 直接可读）与
//      <dir>/last_crash.txt（保底）；
//    * 内容：信号号 / fault 地址 / 线程 id / pc 帧地址数组——符号化离线
//      做（addr2line 对照带符号 .so，帧地址与返回地址差一个偏移可接受，
//      数量级定位足够）；
//    * async-signal-safe 收敛：open/write/close + _Unwind_Backtrace
//      （纯栈遍历无堆分配）+ 手工 hex/dec 格式化（不碰 snprintf/堆）；
//    * 收尾恢复默认 handler 并重发信号——进程按系统语义终止（容器侧
//      崩溃记录照常），不吞系统崩溃链。
// ============================================================================
#include <csignal>
#include <cstring>
#include <ctime>
#include <exception>     // std::set_terminate / current_exception
#include <unistd.h>
#include <fcntl.h>
#include <unwind.h>      // _Unwind_Backtrace：<execinfo.h> backtrace 为
                         // API 33+（NDK 对 API 26 目标不声明）——libunwind
                         // 的此入口全 API 级可用且 signal-safe
#include <android/log.h>

namespace {

char g_dir[512] = {0}; // filesDir（启动期 setCrashDumpDir 注入）
volatile sig_atomic_t g_in_handler = 0;

// _Unwind_Backtrace 回调：收集 PC 帧（coplevel≤64）
struct BtCtx {
    void** frames;
    int    max;
    int    n;
};

_Unwind_Reason_Code btCallback(struct _Unwind_Context* ctx, void* arg) {
    auto* c = static_cast<BtCtx*>(arg);
    if (c->n >= c->max) return _URC_END_OF_STACK;
    if (const uintptr_t ip = _Unwind_GetIP(ctx); ip != 0)
        c->frames[c->n++] = reinterpret_cast<void*>(ip);
    return _URC_NO_REASON;
}

void writeAll(int fd, const char* p, size_t n) {
    while (n > 0) {
        const ssize_t w = ::write(fd, p, n);
        if (w <= 0) return;
        p += w;
        n -= static_cast<std::size_t>(w);
    }
}

// 手工无符号转 hex（崩溃路径不碰 snprintf/CRT 数字格式化）
std::size_t u2hex(unsigned long v, char* out) {
    static const char kDig[] = "0123456789abcdef";
    char tmp[24];
    int n = 0;
    do { tmp[n++] = kDig[v & 0xF]; v >>= 4; } while (v);
    for (int i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
    return static_cast<std::size_t>(n);
}

std::size_t u2dec(unsigned long v, char* out) {
    char tmp[24];
    int n = 0;
    do { tmp[n++] = static_cast<char>('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
    return static_cast<std::size_t>(n);
}

void crashHandler(int sig, siginfo_t* info, void* /*uctx*/) {
    // 重入防御：handler 内再崩（堆/栈已坏）直接交默认终止
    if (g_in_handler) {
        ::signal(sig, SIG_DFL);
        ::raise(sig);
        return;
    }
    g_in_handler = 1;

    void* frames[64];
    BtCtx bt{frames, 64, 0};
    _Unwind_Backtrace(&btCallback, &bt);
    const int nfr = bt.n;

    char buf[4096];
    std::size_t off = 0;
    auto put = [&](const char* s) {
        while (*s && off < sizeof(buf) - 1) buf[off++] = *s++;
    };
    auto puthex = [&](unsigned long v) {
        char h[26];
        h[0] = '0';
        h[1] = 'x';
        u2hex(v, h + 2);
        put(h);
    };
    auto putdec = [&](unsigned long v) {
        char d[26];
        u2dec(v, d);
        put(d);
    };

    put("[FlowDisplay crash] signal=");
    putdec(static_cast<unsigned long>(sig));
    put(" fault_addr=");
    puthex(info ? reinterpret_cast<unsigned long>(info->si_addr) : 0UL);
    put(" pid=");
    putdec(static_cast<unsigned long>(::getpid()));
    put(" time=");
    putdec(static_cast<unsigned long>(::time(nullptr)));
    put("\nbacktrace(pc 帧地址; 用带符号 .so + addr2line -e libflow_display.so 符号化):\n");
    for (int i = 0; i < nfr; ++i) {
        put("  #");
        putdec(static_cast<unsigned long>(i));
        put(" ");
        puthex(reinterpret_cast<unsigned long>(frames[i]));
        put("\n");
    }
    put("基址换算：另读 last_crash_maps.txt 中目标 so 行，"
        "file_off = pc - start + offset列\n");
    // 【v11 OOM 取证】崩溃瞬间内存水位：「同步媒体闪退」已符号化实锤为
    // 堆耗尽（抛点=无害小字符串拼接，连异常对象都分配不出 →
    // __cxa_allocate_exception 直呼 terminate、无活动异常）——水位线
    // 直接佐证 OOM 终值。
    {
        const int sfd = ::open("/proc/self/status", O_RDONLY);
        if (sfd >= 0) {
            static char sbuf[4096]; // 静态省 handler 栈（g_in_handler 串行）
            std::size_t total = 0;
            for (;;) {
                if (total >= sizeof(sbuf) - 1) break;
                const ssize_t n = ::read(sfd, sbuf + total,
                                         sizeof(sbuf) - 1 - total);
                if (n <= 0) break;
                total += static_cast<std::size_t>(n);
            }
            ::close(sfd);
            sbuf[total] = '\0';
            put("内存水位:\n");
            std::size_t i = 0;
            while (i < total) {
                std::size_t e = i;
                while (e < total && sbuf[e] != '\n') ++e;
                const char saved = sbuf[e];
                sbuf[e] = '\0';
                if (std::strncmp(sbuf + i, "VmSize", 6) == 0 ||
                    std::strncmp(sbuf + i, "VmRSS",  5) == 0 ||
                    std::strncmp(sbuf + i, "VmHWM",  5) == 0) {
                    put("  ");
                    put(sbuf + i);
                    put("\n");
                }
                sbuf[e] = saved;
                i = e + 1;
            }
        }
    }
    buf[off] = '\0';

    // 落盘（web 静态根优先——浏览器可读；filesDir 根保底）。
    // 【v10 顺序教训】maps 必须最先写：v9 现场 crash.txt 完整而 maps 缺失
    // ——handler 跑在崩溃线程原栈（无 SA_ONSTACK），栈余量耗尽于中段；
    // maps 是帧地址符号化的唯一钥匙，不许死在半路。
    if (g_dir[0]) {
        // ---- ① maps 全量（各 so 加载基址 + offset 列，addr2line 必需）----
        // 纯 open/read/write 系统调用，async-signal-safe（无堆分配、无 CRT
        // 格式化）；缓冲静态化省 16KB handler 栈（g_in_handler 保证串行）。
        static char mbuf[16384];
        const char* mrels[2] = {"/web/last_crash_maps.txt",
                                "/last_crash_maps.txt"};
        for (const char* mrel : mrels) {
            char mpath[640];
            std::size_t d = 0;
            while (g_dir[d] && d < sizeof(mpath) - 1) { mpath[d] = g_dir[d]; ++d; }
            const char* r = mrel;
            while (*r && d < sizeof(mpath) - 1) mpath[d++] = *r++;
            mpath[d] = '\0';
            const int mfd = ::open(mpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (mfd < 0) continue;
            const int rfd = ::open("/proc/self/maps", O_RDONLY);
            if (rfd >= 0) {
                for (;;) {
                    const ssize_t n = ::read(rfd, mbuf, sizeof(mbuf));
                    if (n <= 0) break;
                    writeAll(mfd, mbuf, static_cast<std::size_t>(n));
                }
                ::close(rfd);
            }
            ::close(mfd);
        }
        // ---- ② backtrace 文本 ----
        char path[640];
        const char* rels[2] = {"/web/last_crash.txt", "/last_crash.txt"};
        for (const char* rel : rels) {
            std::size_t d = 0;
            while (g_dir[d] && d < sizeof(g_dir) - 1) { path[d] = g_dir[d]; ++d; }
            const char* r = rel;
            while (*r && d < sizeof(path) - 1) path[d++] = *r++;
            path[d] = '\0';
            const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) {
                writeAll(fd, buf, off);
                ::close(fd);
            }
        }
    }
    __android_log_print(ANDROID_LOG_ERROR, "FlowDisplay.Crash", "%s", buf);

    // 交还系统：按默认语义终止（SIGABRT→abort 语义；SIGSEGV→段错误终止）
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}

} // namespace

void setCrashDumpDir(const char* utf8_dir) {
    if (!utf8_dir || !*utf8_dir) return;
    std::size_t i = 0;
    for (; utf8_dir[i] && i < sizeof(g_dir) - 1; ++i) g_dir[i] = utf8_dir[i];
    g_dir[i] = '\0';
}

void installCrashDump() {
    // 【只注册一次】重复调用安全（同 Windows 版守卫语义）
    static const bool installed = [] {
        // 【terminate 留证 2026-11-24】SIGABRT 的最大来源 = uncaught 异常
        // （std::terminate 终点；libc++ 的 "terminating with uncaught
        // exception" 走 logcat——卓易通容器内宿主侧拿不到）。abort 前拦截：
        // 把异常类型/what() 落 <dir>/web/last_terminate.txt（浏览器
        // http://IP:8995/last_terminate.txt 直接读）——与 SIGABRT handler
        // 链式（本 handler 写完 std::abort() → SIGABRT → crashHandler 落
        // backtrace+maps），三文件拼出完整现场。terminate 时堆通常可用
        //（异常对象未析构），std::string 暂用无碍。
        std::set_terminate([] {
            char msg[1024];
            std::size_t off = 0;
            auto puts_ = [&msg, &off](const char* s) {
                while (*s && off < sizeof(msg) - 1) msg[off++] = *s++;
            };
            puts_("uncaught exception");
            try {
                if (auto ep = std::current_exception())
                    std::rethrow_exception(ep);
                else
                    puts_("(terminate with no active exception -- direct abort/assert)");
            } catch (const std::exception& e) {
                puts_(": "); puts_(e.what());
            } catch (...) {
                puts_(": non-standard exception type");
            }
            msg[off] = '\0';
            if (g_dir[0]) {
                char tpath[640];
                std::size_t d = 0;
                while (g_dir[d] && d < sizeof(tpath) - 1) { tpath[d] = g_dir[d]; ++d; }
                const char* trel = "/web/last_terminate.txt";
                const char* r = trel;
                while (*r && d < sizeof(tpath) - 1) tpath[d++] = *r++;
                tpath[d] = '\0';
                const int tfd = ::open(tpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (tfd >= 0) { writeAll(tfd, msg, off); ::close(tfd); }
            }
            __android_log_print(ANDROID_LOG_ERROR, "FlowDisplay.Crash", "%s", msg);
            std::abort();
        });
        // 【v10 备栈】信号 handler 换独立备栈跑（SA_ONSTACK + 128KB 静态
        // 区）：崩溃线程原栈余量不足时（深栈 terminate/段错误）handler
        // 自身再崩=只留半份现场——v9 实测 crash.txt 完整而 maps 缺失。
        // 静态 BSS 数组（非堆），g_in_handler 保证串行访问。
        static char altstack[128 * 1024];
        stack_t ss;
        ss.ss_sp    = altstack;
        ss.ss_size  = sizeof(altstack);
        ss.ss_flags = 0;
        ::sigaltstack(&ss, nullptr);
        struct sigaction sa {};
        sa.sa_sigaction = &crashHandler;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        ::sigaction(SIGSEGV, &sa, nullptr);
        ::sigaction(SIGBUS,  &sa, nullptr);
        ::sigaction(SIGFPE,  &sa, nullptr);
        ::sigaction(SIGILL,  &sa, nullptr);
        ::sigaction(SIGABRT, &sa, nullptr); // uncaught 异常/terminate 链终点
        ::sigaction(SIGTRAP, &sa, nullptr);
        return true;
    }();
    (void)installed;
}

#else // 其余平台：空实现（跨平台编译不破）

void setCrashDumpDir(const char*) {}

void installCrashDump() {}

#endif // _WIN32
