// ============================================================================
//  CrashDump.hpp —— Windows 崩溃现场捕获（2026-11-05"连续添加屏幕崩溃"
//  排障基建）：未处理异常 → exe 旁写 crash-<时间戳>.dmp 小型转储。
//
//  用途：用户侧复现的崩溃（无终端/无调试器）靠 .dmp 文件一锤定音——
//  dump 含全部线程栈 + 异常上下文 + 模块表，windbg/cdb 直接打开看崩溃帧。
//  仅 Windows 生效；其他平台为空实现（跨平台编译不破）。
// ============================================================================
#pragma once

/// 安装未处理异常过滤器（进程级一次）。崩溃时写 crash-<时间戳>.dmp 到
/// exe 同目录 + stderr 提示路径。重复调用安全（只注册一次）。
/// 【2026-11-16 去 ms 命名空间】进程级崩溃布防是全局基建，全局名直呼
/// （main 两端调用不再带 ms:: 前缀）。
void installCrashDump();

/// 【2026-11-24 Android】注入崩溃现场落盘目录（filesDir 绝对路径）：
/// 信号 handler 写 <dir>/web/last_crash.txt + <dir>/last_crash.txt——
/// 前者经 display 自身 HTTP 静态根浏览器可读（卓易通容器内无法用宿主
/// hdc 读 logcat/tombstone，证据必须自带降落伞）。须在 installCrashDump
/// 之后、主循环开始前调用。Windows/其余平台空实现。
void setCrashDumpDir(const char* utf8_dir);

/// 【2026-12-07 abort 家族拦截】主动上报致命事件（调用方自行 abort）。
/// 背景：c0000409 data=7（FAST_FAIL_FATAL_APP_EXIT）的三大来源里，
/// qFatal（Qt6 qAbort 直呼 __fastfail）与 CRT invalid_parameter/purecall
/// 都**不经过 std::terminate / SEH 过滤器 / SIGABRT 可拦范围之外的字段**
/// ——2026-12-07 live 窗口捕获崩溃（两次 abort、零 dmp、零日志）实证。
/// 本函数写 crash-<时间戳>.txt（致命原因 + 调用栈 module!RVA）+
/// crash-<时间戳>.dmp 后返回，调用方自行决定 abort。文本仅几 KB——
/// 磁盘满时 dmp 可能失败，文本仍是最后证据。
void captureFatalMessage(const char* utf8_text);
