// ============================================================================
//  discovery.cpp —— MergePlayer 局域网发现应答器实现
// ============================================================================

#include "discovery.hpp"

#include "json_util.hpp"
#include "standalone_api.hpp"   // DISPLAY_VERSION

#include <algorithm>
#include <cctype>
#include <cstring>

#include <Poco/Exception.h>
#include <Poco/Net/IPAddress.h>
#include <Poco/Net/NetworkInterface.h>
#include <Poco/Net/SocketAddress.h>
#include <Poco/Timespan.h>

#ifdef _WIN32
// winsock2 必须先于 windows.h（同 TU include 顺序铁律，见 main.cpp 头注释）。
#include <winsock2.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

namespace media_api {
namespace {

constexpr int kRecvTimeoutMs = 200;

/// 判断请求是否为发现探测：JSON 的 {"type":"flow_discover"} 或文本 FLOW_DISCOVER。
bool is_discover_request(const std::string& datagram) {
    std::string type;
    if (extract_string_field(datagram, "type", type))
        return type == "flow_discover";
    // 文本兼容分支（编辑器端同款）：去掉首尾空白后前缀匹配。
    std::size_t begin = 0;
    while (begin < datagram.size() &&
           std::isspace(static_cast<unsigned char>(datagram[begin]))) ++begin;
    return datagram.compare(begin, std::string::npos, "FLOW_DISCOVER") == 0;
}

/// 取 SocketAddress 的 IPv4 数值（主机序）；非 IPv4 返回 0。
std::uint32_t ipv4_of(const Poco::Net::SocketAddress& addr) {
    const Poco::Net::IPAddress& ip = addr.host();
    if (ip.family() != Poco::Net::IPAddress::IPv4) return 0;
    const struct in_addr* in = reinterpret_cast<const struct in_addr*>(ip.addr());
    return ntohl(in->S_un.S_addr);
}

}  // namespace

DiscoveryResponder::DiscoveryResponder(Config cfg) : cfg_(std::move(cfg)) {}

DiscoveryResponder::~DiscoveryResponder() { stop(); }

bool DiscoveryResponder::start(std::string& err) {
    if (cfg_.http_port <= 0) {
        err = "http control plane disabled";
        return false;
    }
    if (running_.load(std::memory_order_acquire)) return true;

    try {
        // reuse=true：与编辑器端 QUdpSocket::ShareAddress 共绑 8993，
        // 并支持本机多 MergePlayer 实例（各自不同 http_port）同时应答。
        socket_.bind(Poco::Net::SocketAddress(
                         Poco::Net::IPAddress(), cfg_.discovery_port), true);
        socket_.setReceiveTimeout(Poco::Timespan(0, kRecvTimeoutMs * 1000));
    } catch (const Poco::Exception& ex) {
        err = ex.displayText();
        try { socket_.close(); } catch (...) {}
        return false;
    }

#ifdef _WIN32
    // display 有自重启（CreateProcess bInheritHandles=TRUE）：标记 socket
    // 不可继承，避免旧实例句柄被新进程带走造成幽灵占用（同 SyncUdp）。
    {
        HANDLE h = reinterpret_cast<HANDLE>(socket_.impl()->sockfd());
        ::SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
    }
#endif

    running_.store(true, std::memory_order_release);
    recv_thread_ = std::thread(&DiscoveryResponder::recv_loop, this);
    return true;
}

void DiscoveryResponder::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;
    // close 唤醒阻塞中的 receiveFrom（超时异常路径也会再检查 running_）。
    try { socket_.close(); } catch (...) {}
    if (recv_thread_.joinable()) recv_thread_.join();
}

std::string DiscoveryResponder::pick_host(const Poco::Net::SocketAddress& peer) const {
    const std::uint32_t peer_v4 = ipv4_of(peer);
    if (peer_v4 == 0) return "127.0.0.1";

    // 回环请求回回环地址（Viewer 与 display 同机时用）。
    const std::uint32_t loopback = 0x7F000000u;
    if ((peer_v4 & 0xFF000000u) == loopback) return "127.0.0.1";

    std::string fallback;
    try {
        const auto interfaces = Poco::Net::NetworkInterface::list();
        for (const auto& iface : interfaces) {
            if (!iface.isUp()) continue;
            const Poco::Net::IPAddress& ip = iface.address();
            if (ip.family() != Poco::Net::IPAddress::IPv4 || ip.isLoopback()) continue;
            const struct in_addr* in = reinterpret_cast<const struct in_addr*>(ip.addr());
            const std::uint32_t local = ntohl(in->S_un.S_addr);
            const Poco::Net::IPAddress& mask_ip = iface.subnetMask();
            const struct in_addr* mask_in =
                reinterpret_cast<const struct in_addr*>(mask_ip.addr());
            const std::uint32_t mask =
                mask_ip.family() == Poco::Net::IPAddress::IPv4
                    ? ntohl(mask_in->S_un.S_addr) : 0xFFFFFF00u;
            if (fallback.empty()) fallback = ip.toString();
            if ((peer_v4 & mask) == (local & mask)) return ip.toString();
        }
    } catch (...) {
        // 网卡枚举失败时退回首个非回环地址（下方 fallback）。
    }
    return fallback.empty() ? "127.0.0.1" : fallback;
}

std::string DiscoveryResponder::build_reply(const Poco::Net::SocketAddress& peer) const {
    std::string project;
    if (cfg_.project_provider) {
        try { project = cfg_.project_provider(); } catch (...) { project.clear(); }
    }

    std::string payload;
    payload.reserve(320);
    payload += "{\"type\":\"flow_discover_reply\",\"v\":1";
    payload += ",\"kind\":\"mergeplayer\"";
    payload += ",\"name\":\"MergePlayer\"";
    payload += ",\"version\":\"" + std::string(DISPLAY_VERSION) + "\"";
    payload += ",\"host\":\"" + json_escape(pick_host(peer)) + "\"";
    payload += ",\"port\":" + std::to_string(cfg_.http_port);
    payload += ",\"project\":\"" + json_escape(project) + "\"";
    payload += ",\"player_id\":\"" + json_escape(cfg_.player_id) + "\"";
    payload += ",\"mode\":\"" + json_escape(cfg_.mode) + "\"}";
    return payload;
}

void DiscoveryResponder::recv_loop() {
    while (running_.load(std::memory_order_acquire)) {
        char buf[2048];
        Poco::Net::SocketAddress sender;
        int n = 0;
        try {
            n = socket_.receiveFrom(buf, sizeof(buf), sender);
        } catch (const Poco::TimeoutException&) {
            continue;  // 轮询超时：检查 running_ 后继续
        } catch (const Poco::Exception&) {
            if (!running_.load(std::memory_order_acquire)) break;
            continue;  // 瞬时错误不退出应答器
        }
        if (n <= 0 || !running_.load(std::memory_order_acquire)) continue;

        const std::string datagram(buf, static_cast<std::size_t>(n));
        if (!is_discover_request(datagram)) continue;

        const std::string payload = build_reply(sender);
        try {
            socket_.sendTo(payload.data(), static_cast<int>(payload.size()), sender);
        } catch (const Poco::Exception&) {
            // UDP 单播失败（对端已退出等）——忽略，下一次请求照常应答。
        }
    }
}

}  // namespace media_api
