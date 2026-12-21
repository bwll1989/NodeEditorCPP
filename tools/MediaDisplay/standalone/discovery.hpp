// ============================================================================
//  discovery —— MergePlayer 局域网发现应答器（与 MergeLink 共用 UDP 8993）
//
//  协议（与 src/Widget/ExternalControl/HttpServer.cpp 的编辑器端一致）：
//    请求 → {"type":"flow_discover","v":1}  或文本 FLOW_DISCOVER
//    应答 ← {"type":"flow_discover_reply","v":1,"kind":"mergeplayer",
//            "name":"MergePlayer","version":"...","host":"...",
//            "port":8995,"project":"<active timeline>","player_id":"...",
//            "mode":"standalone|sync"}
//
//  port 必须是 HTTP 控制面端口（Args::http_port），不是 Editor→Player 的
//  TCP 17100 同步口——MergeLinkViewer 拿到后是 navigate 到 http://host:port/。
//  http_port=0（控制面禁用）时不启动应答器：没有可导航的页面。
//
//  线程模型：start() 起一个接收线程，200ms 超时轮询以便快速退出；stop()
//  置 atomic 旗标 → close socket 唤醒 receiveFrom → join。析构兜底 stop()。
//  与 SyncUdp 同款收尾纪律（quit→wait→join，禁止 deleteLater 式延迟析构）。
// ============================================================================

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include <Poco/Net/DatagramSocket.h>
#include <Poco/Net/SocketAddress.h>

namespace media_api {

/// 与 src/Common/AppConfig/ConstantDefines.h 的 FLOW_DISCOVERY_PORT 同步。
inline constexpr std::uint16_t kDiscoveryPort = 8993;

class DiscoveryResponder {
public:
    struct Config {
        std::uint16_t discovery_port = kDiscoveryPort;
        int http_port = 0;                    ///< 0 = 不启动（控制面禁用）
        std::string mode = "standalone";
        std::string player_id;
        /// 当前活跃时间轴 id（可空）；每次回包时调用，读注册表内部锁。
        std::function<std::string()> project_provider;
    };

    explicit DiscoveryResponder(Config cfg);
    ~DiscoveryResponder();

    DiscoveryResponder(const DiscoveryResponder&) = delete;
    DiscoveryResponder& operator=(const DiscoveryResponder&) = delete;

    /// 绑定并启动接收线程。http_port<=0 直接返回 false（不启动）。
    bool start(std::string& err);
    /// 幂等：置停止旗标 → close → join。
    void stop();

    bool running() const { return running_.load(std::memory_order_acquire); }

private:
    void recv_loop();
    /// 按请求方 IP 选本机同子网地址（多网卡现场）；peer 为回环时返回 127.0.0.1。
    std::string pick_host(const Poco::Net::SocketAddress& peer) const;
    std::string build_reply(const Poco::Net::SocketAddress& peer) const;

    Config cfg_;
    Poco::Net::DatagramSocket socket_;
    std::atomic<bool> running_{false};
    std::thread recv_thread_;
};

}  // namespace media_api
