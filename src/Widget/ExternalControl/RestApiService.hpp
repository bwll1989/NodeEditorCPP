#pragma once
#include <QObject>
#include <QPointer>
#include <QJsonObject>
#include <functional>
#include <string>
#include <memory>

namespace Poco {
    namespace Net {
        class HTTPServerRequest;
        class HTTPServerResponse;
    }
}

class CustomDataFlowGraphModel;
class ScheduledTaskModel;

namespace Flow {

/**
 * @brief REST v1 独立服务（/api/v1/graph、/api/v1/tasks）——供 MCP / 外部工具增量编辑。
 *
 * 【2026-12-16 自 NodeHttpServer 拆出】页面服务（静态页 / WS 广播 / 上传下载 /
 * 布局动作库）与机器对机器的管理面（REST v1）受众与安全模型不同，拆为独立类：
 * - 逻辑独立：请求解析 + 主线程派发全部内聚本类，不依赖 NodeHttpServer；
 * - 端口复用：仍挂 NodeHttpServer（:8992）同一路由层，不新增监听端口；
 * - 开关控制：路由层逐请求读 ConfigManager（Network/RestApiEnabled，默认关，
 *   Settings 打开后即时生效，无需重启端口）；
 * - Runtime 硬禁用：MergeLink Runtime 不装配本服务（未装配 = /api/v1/* 恒 404），
 *   仅保留页面服务（flow 上传打开 / Web 控制页 / UDP 发现不受影响）。
 *
 * 线程模型：handle* 在 Poco 工作线程执行，只做请求解析；模型操作经
 * executeGraphOp / executeTaskOp 以 BlockingQueuedConnection 派发到主线程
 * （本对象构造于主线程，与 GUI 同线程串行，无需加锁）。
 */
class RestApiService final : public QObject {
    Q_OBJECT
public:
    explicit RestApiService(QObject* parent = nullptr);
    ~RestApiService() override;

    /** @brief 尝试接管 /api/v1/* 请求；@return false 表示非本服务路由（不接管） */
    bool handleRequest(Poco::Net::HTTPServerRequest& request,
                       Poco::Net::HTTPServerResponse& response,
                       const std::string& path);

    // 函数级注释：注册当前活动数据流图模型（必须主线程调用；析构后 QPointer 自动失效）
    void setGraphApiModel(CustomDataFlowGraphModel* model) { _graphApiModel = model; }
    // 函数级注释：注册计划任务模型（必须主线程调用；析构后 QPointer 自动失效）
    void setTaskModel(ScheduledTaskModel* model) { _taskModel = model; }

    /**
     * @brief 在主线程同步执行节点图操作（供 HTTP 工作线程调用）。
     * 未注册模型时返回 {"ok":false,"error":"graph_unavailable"}。
     */
    QJsonObject executeGraphOp(const std::function<QJsonObject(CustomDataFlowGraphModel*)>& op);

    /**
     * @brief 在主线程同步执行计划任务操作（供 HTTP 工作线程调用）。
     * 未注册模型时返回 {"ok":false,"error":"tasks_unavailable"}。
     */
    QJsonObject executeTaskOp(const std::function<QJsonObject(ScheduledTaskModel*)>& op);

    /** @brief Settings 开关（Network/RestApiEnabled）实时读取，即时生效 */
    static bool enabled();

private:
    // 函数级注释：REST v1 节点图操作（/api/v1/graph[/nodes|/connections]）
    void handleGraphApi(Poco::Net::HTTPServerRequest& request,
                        Poco::Net::HTTPServerResponse& response,
                        const std::string& subPath);
    // 函数级注释：REST v1 计划任务（/api/v1/tasks）
    void handleTasksApi(Poco::Net::HTTPServerRequest& request,
                        Poco::Net::HTTPServerResponse& response,
                        const std::string& subPath);

    /// 当前活动数据流模型（仅主线程写入，functor 在主线程读取）
    QPointer<CustomDataFlowGraphModel> _graphApiModel;
    /// 计划任务模型（仅主线程写入，functor 在主线程读取）
    QPointer<ScheduledTaskModel> _taskModel;
};

} // namespace Flow
