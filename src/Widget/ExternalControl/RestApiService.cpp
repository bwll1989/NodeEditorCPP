#include "RestApiService.hpp"

#include "../NodeWidget/CustomDataFlowGraphModel.h" // REST v1 节点图 API：主线程直接操作图模型
#include "../CalendarWidget/ScheduledTaskModel.hpp"

#include "Common/AppConfig/ConfigManager.h"

#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/Net/HTTPServerResponse.h>
#include <Poco/Net/HTTPResponse.h>
#include <Poco/StreamCopier.h>
#include <Poco/Exception.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QJsonParseError>
#include <QSet>
#include <QMetaObject>
#include <QThread>
#include <QDateTime>

#include <cmath>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <sstream>
#include <vector>
#include <algorithm>

using namespace Poco::Net;
using namespace Flow;

// ======================================================================
// REST v1 独立服务（RestApiService）—— 自 NodeHttpServer 迁出：
//   /api/v1/graph  节点图增量编辑（GET/POST/PATCH/DELETE）
//   /api/v1/tasks  计划任务 CRUD
// 消费方 = MCP / 外部工具（mcp/mergelink-mcp）。Settings 开关默认关；
// MergeLink Runtime 不装配本服务（/api/v1/* 恒 404，页面服务不受影响）。
// ======================================================================

namespace {

/** @brief 构造统一的 {"ok":false,"error":"..."} 失败对象 */
QJsonObject errorJson(const QString& error) {
    QJsonObject obj;
    obj[QStringLiteral("ok")] = false;
    obj[QStringLiteral("error")] = error;
    return obj;
}

/** @brief 统一 JSON 应答（no-cache，与页面 API 同策略） */
void sendRestJsonResponse(HTTPServerResponse& response,
                          const std::string& json,
                          HTTPResponse::HTTPStatus status = HTTPResponse::HTTP_OK) {
    response.setStatus(status);
    response.setContentType("application/json; charset=utf-8");
    response.set("Cache-Control", "no-cache");
    std::ostream& ostr = response.send();
    ostr << json;
}

/** @brief QJsonObject 版统一应答 */
void sendRestJsonObject(HTTPServerResponse& response,
                        const QJsonObject& obj,
                        HTTPResponse::HTTPStatus status = HTTPResponse::HTTP_OK) {
    sendRestJsonResponse(response, QJsonDocument(obj).toJson(QJsonDocument::Compact).toStdString(), status);
}

/** @brief 简单失败应答（errorJson + 状态码） */
void sendRestError(HTTPServerResponse& response, const char* error, HTTPResponse::HTTPStatus status) {
    sendRestJsonObject(response, errorJson(error), status);
}

/**
 * @brief ops 返回结果统一应答：ok=true → 200；error 命中 notFoundErrors → 404；其余失败 → 400。
 */
void sendRestResult(HTTPServerResponse& response,
                    const QJsonObject& result,
                    std::initializer_list<const char*> notFoundErrors) {
    HTTPResponse::HTTPStatus status = HTTPResponse::HTTP_OK;
    if (!result.value(QStringLiteral("ok")).toBool()) {
        const QString error = result.value(QStringLiteral("error")).toString();
        bool notFound = false;
        for (const char* name : notFoundErrors) {
            if (error == QLatin1String(name)) { notFound = true; break; }
        }
        status = notFound ? HTTPResponse::HTTP_NOT_FOUND : HTTPResponse::HTTP_BAD_REQUEST;
    }
    sendRestJsonObject(response, result, status);
}

/**
 * @brief 读取并解析请求体为 JSON Object。
 * @return true 表示成功（body 已填充；GET 空体也返回 true）；false 表示已写入错误应答
 */
bool readJsonBody(HTTPServerRequest& request, HTTPServerResponse& response, QJsonObject& body)
{
    try {
        std::istream& in = request.stream();
        std::ostringstream raw;
        Poco::StreamCopier::copyStream(in, raw);
        if (raw.str().empty()) return true;
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(raw.str()), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            sendRestError(response, "invalid_json", HTTPResponse::HTTP_BAD_REQUEST);
            return false;
        }
        body = doc.object();
        return true;
    } catch (const std::exception&) {
        sendRestError(response, "read_body_failed", HTTPResponse::HTTP_BAD_REQUEST);
        return false;
    }
}

/** @brief 解析十进制数字串（最长 maxDigits 位），拒绝空串与非数字 */
bool parseNumericText(const std::string& text, int maxDigits, unsigned long long& out) {
    if (text.empty() || text.size() > static_cast<size_t>(maxDigits)) return false;
    for (char ch : text) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) return false;
    }
    out = std::strtoull(text.c_str(), nullptr, 10);
    return true;
}

/** @brief 解析十进制无符号整数（节点/端口 ID），拒绝空串、非数字与越界 */
bool parseGraphId(const std::string& text, quint32& out) {
    unsigned long long value = 0;
    if (!parseNumericText(text, 10, value) || value > 0xFFFFFFFFull) return false;
    out = static_cast<quint32>(value);
    return true;
}

/** @brief 从 JSON 数值解析节点/端口 ID（非负整数，double 精度内安全） */
bool parseNodeIdValue(const QJsonValue& value, quint32& out) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (number < 0.0 || number > 4294967295.0 || number != std::floor(number)) return false;
    out = static_cast<quint32>(number);
    return true;
}

/** @brief 连线 ID → JSON（snake_case 字段） */
QJsonObject connectionToJson(const QtNodes::ConnectionId& cid) {
    QJsonObject obj;
    obj[QStringLiteral("out_node")] = static_cast<qint64>(cid.outNodeId);
    obj[QStringLiteral("out_port")] = static_cast<qint64>(cid.outPortIndex);
    obj[QStringLiteral("in_node")] = static_cast<qint64>(cid.inNodeId);
    obj[QStringLiteral("in_port")] = static_cast<qint64>(cid.inPortIndex);
    return obj;
}

/** @brief 标准的 "节点不存在" 错误 JSON */
QJsonObject nodeNotFoundJson() {
    return errorJson(QStringLiteral("node_not_found"));
}

/** @brief 标准的 "服务未使能/未装配" 404 应答（管理面默认关闭时的统一语义） */
void sendRestDisabled(HTTPServerResponse& response) {
    sendRestJsonObject(response, errorJson("rest_api_disabled"), HTTPResponse::HTTP_NOT_FOUND);
}

/** @brief 按 '/' 拆分子路径段（如 "/nodes/12" → ["nodes", "12"]） */
std::vector<std::string> splitSubPath(const std::string& subPath) {
    std::vector<std::string> segs;
    std::string cur;
    for (const char ch : subPath) {
        if (ch == '/') {
            if (!cur.empty()) {
                segs.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(ch);
        }
    }
    if (!cur.empty()) segs.push_back(cur);
    return segs;
}

// 计划任务 scheduled.time 归一化：模型层（ScheduledTaskModel::scheduledFromJson）只认
// "yyyy/MM/dd HH:mm:ss" 完整日期时间，纯时刻会解析失败并静默丢失。
// 与 GUI 语义（TaskItemWidget：绑定日期无效时取当天）对齐——纯 "HH:mm:ss" 补当天日期。
QString normalizeScheduledTime(const QString& raw)
{
    if (QDateTime::fromString(raw, QStringLiteral("yyyy/MM/dd HH:mm:ss")).isValid())
        return raw;
    const QTime tod = QTime::fromString(raw, QStringLiteral("HH:mm:ss"));
    if (tod.isValid()) {
        return QDate::currentDate().toString(QStringLiteral("yyyy/MM/dd")) + QLatin1Char(' ') + raw;
    }
    return raw;
}

/** @brief 对任务 JSON 的 scheduled.time 做归一化（完整结构写法同样容忍纯时刻） */
void normalizeScheduledTimeInObject(QJsonObject& body)
{
    if (!body.contains(QStringLiteral("scheduled"))) return;
    QJsonObject sched = body.value(QStringLiteral("scheduled")).toObject();
    if (sched.contains(QStringLiteral("time"))) {
        sched[QStringLiteral("time")] = normalizeScheduledTime(sched.value(QStringLiteral("time")).toString());
        body[QStringLiteral("scheduled")] = sched;
    }
}

} // namespace

RestApiService::RestApiService(QObject* parent) : QObject(parent) {}

RestApiService::~RestApiService() = default;

bool RestApiService::enabled()
{
    // 每次请求实时读配置：Settings 切换开关即时生效，无需重启端口
    return ConfigManager::instance().isRestApiEnabled();
}

bool RestApiService::handleRequest(HTTPServerRequest& request,
                                   HTTPServerResponse& response,
                                   const std::string& path)
{
    // 命名空间路由：tasks / graph；非 /api/v1/* 返回 false 交还上层。
    // 严格前缀：前缀后必须是结尾或 '/'（避免 "/api/v1/tasksX" 误入 tasks 路由）
    const char* ns = nullptr;
    if (path.rfind("/api/v1/tasks", 0) == 0 && (path.size() == 13 || path[13] == '/')) ns = "/api/v1/tasks";
    else if (path.rfind("/api/v1/graph", 0) == 0 && (path.size() == 13 || path[13] == '/')) ns = "/api/v1/graph";
    if (ns == nullptr) return false;

    if (!enabled()) {
        sendRestDisabled(response);
        return true;
    }
    const std::string prefix(ns);
    const std::string subPath = path.substr(prefix.size());
    if (prefix == "/api/v1/tasks") {
        handleTasksApi(request, response, subPath);
    } else {
        handleGraphApi(request, response, subPath);
    }
    return true;
}

namespace {

/**
 * @brief 在 owner（主线程）上同步执行模型操作，供 HTTP 工作线程调用。
 * 未注册模型返回 unavailableError；op 抛异常则返回 "<exceptionPrefix>: <what>"。
 * 模型只在主线程构造/析构：functor 在主线程读取 QPointer 无竞态；
 * BlockingQueuedConnection 阻塞的是 Poco 工作线程，不影响 GUI 事件循环。
 */
template <typename ModelT>
QJsonObject executeModelOp(QObject* owner,
                           const QPointer<ModelT>& model,
                           const char* unavailableError,
                           const char* exceptionPrefix,
                           const std::function<QJsonObject(ModelT*)>& op)
{
    const QJsonObject unavailable = errorJson(unavailableError);
    // 防御：若恰在主线程调用则直接执行（正常路径来自 Poco 工作线程）
    if (QThread::currentThread() == owner->thread()) {
        return model ? op(model.data()) : unavailable;
    }
    QJsonObject result;
    QMetaObject::invokeMethod(owner, [&model, &op, &result, unavailable, exceptionPrefix]() {
        if (!model) {
            result = unavailable;
            return;
        }
        try {
            result = op(model.data());
        } catch (const std::exception& e) {
            result = errorJson(QStringLiteral("%1: %2")
                                   .arg(QLatin1String(exceptionPrefix))
                                   .arg(QString::fromLocal8Bit(e.what())));
        }
    }, Qt::BlockingQueuedConnection);
    return result;
}

} // namespace

QJsonObject RestApiService::executeGraphOp(const std::function<QJsonObject(CustomDataFlowGraphModel*)>& op)
{
    return executeModelOp(this, _graphApiModel, "graph_unavailable", "graph_op_exception", op);
}

QJsonObject RestApiService::executeTaskOp(const std::function<QJsonObject(ScheduledTaskModel*)>& op)
{
    return executeModelOp(this, _taskModel, "tasks_unavailable", "task_op_exception", op);
}

// ----------------------------------------------------------------------
// REST v1 节点图（/api/v1/graph）—— 主线程派发（executeGraphOp），HTTP 工作线程只解析
// ----------------------------------------------------------------------

void RestApiService::handleGraphApi(HTTPServerRequest& request,
                                    HTTPServerResponse& response,
                                    const std::string& subPath) {
    const std::string method = request.getMethod();

    // 读取请求体（GET 允许空体；POST/PATCH 必须为 JSON Object）
    QJsonObject body;
    if (!readJsonBody(request, response, body)) return;

    // 拆分子路径段（如 "/nodes/12" → ["nodes", "12"]）
    std::vector<std::string> segs = splitSubPath(subPath);

    auto fail = [&response](const char* error, HTTPResponse::HTTPStatus status) {
        sendRestError(response, error, status);
    };
    // ops 返回的 JSON 统一按 ok/error 映射状态码（404 保留语义，其余失败 400）
    auto sendResult = [&response](const QJsonObject& result) {
        sendRestResult(response, result, {"node_not_found", "connection_not_found"});
    };
    // 连线四元组：snake_case 为主，兼容 camelCase（outNode/outPort/inNode/inPort）
    auto bodyId = [&body](const char* snakeKey, const char* camelKey, quint32& out) -> bool {
        QJsonValue value = body.value(QLatin1String(snakeKey));
        if (!value.isDouble()) value = body.value(QLatin1String(camelKey));
        return parseNodeIdValue(value, out);
    };

    // ---------------- GET /api/v1/graph —— 读取当前图（导航栈当前层） ----------------
    if (segs.empty()) {
        if (method != "GET") {
            fail("method_not_allowed", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }
        sendResult(executeGraphOp([](CustomDataFlowGraphModel* model) -> QJsonObject {
            QJsonObject graph;
            graph[QStringLiteral("ok")] = true;
            graph[QStringLiteral("alias")] = model->modelAlias();
            QJsonArray nodes;
            for (const NodeId nodeId : model->allNodeIds()) {
                QJsonObject node;
                node[QStringLiteral("id")] = static_cast<qint64>(nodeId);
                node[QStringLiteral("type")] = model->nodeData(nodeId, NodeRole::Type).toString();
                const QPointF pos = model->nodeData(nodeId, NodeRole::Position).value<QPointF>();
                QJsonObject posObj;
                posObj[QStringLiteral("x")] = pos.x();
                posObj[QStringLiteral("y")] = pos.y();
                node[QStringLiteral("position")] = posObj;
                node[QStringLiteral("input_count")] = static_cast<qint64>(model->nodeData(nodeId, NodeRole::InPortCount).toUInt());
                node[QStringLiteral("output_count")] = static_cast<qint64>(model->nodeData(nodeId, NodeRole::OutPortCount).toUInt());
                node[QStringLiteral("muted")] = model->nodeData(nodeId, NodeRole::Muted).toBool();
                node[QStringLiteral("remarks")] = model->nodeData(nodeId, NodeRole::Remarks).toString();
                nodes.append(node);
            }
            graph[QStringLiteral("nodes")] = nodes;

            QJsonArray conns;
            QSet<QString> seen;
            for (const NodeId nodeId : model->allNodeIds()) {
                for (const ConnectionId& cid : model->allConnectionIds(nodeId)) {
                    const QString key = QStringLiteral("%1:%2:%3:%4")
                                            .arg(cid.outNodeId)
                                            .arg(cid.outPortIndex)
                                            .arg(cid.inNodeId)
                                            .arg(cid.inPortIndex);
                    if (seen.contains(key)) continue;
                    seen.insert(key);
                    conns.append(connectionToJson(cid));
                }
            }
            graph[QStringLiteral("connections")] = conns;
            return graph;
        }));
        return;
    }

    // ---------------- POST /nodes —— 创建节点 ----------------
    if (segs.size() == 1 && segs[0] == "nodes") {
        if (method != "POST") {
            fail("method_not_allowed", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }
        const QString nodeType = body.value(QStringLiteral("type")).toString().trimmed();
        if (nodeType.isEmpty()) {
            fail("missing_or_invalid_type", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        double posX = 0.0;
        double posY = 0.0;
        bool hasPos = false;
        const QJsonValue posValue = body.value(QStringLiteral("position"));
        if (posValue.isObject()) {
            const QJsonObject posObj = posValue.toObject();
            posX = posObj.value(QStringLiteral("x")).toDouble();
            posY = posObj.value(QStringLiteral("y")).toDouble();
            hasPos = true;
        }
        sendResult(executeGraphOp([&](CustomDataFlowGraphModel* model) -> QJsonObject {
            const NodeId newNodeId = model->addNode(nodeType);
            if (newNodeId == QtNodes::InvalidNodeId) {
                QJsonObject obj;
                obj[QStringLiteral("ok")] = false;
                obj[QStringLiteral("error")] = QStringLiteral("unknown_node_type");
                obj[QStringLiteral("type")] = nodeType;
                return obj;
            }
            // 未指定位置时按现有节点数瀑布排布，避免全部叠在原点
            if (!hasPos) {
                const size_t count = model->allNodeIds().size();
                posX = 60.0 * static_cast<double>(count % 10);
                posY = 60.0 * static_cast<double>((count / 10) % 8);
            }
            model->setNodeData(newNodeId, NodeRole::Position, QPointF(posX, posY));
            QJsonObject obj;
            obj[QStringLiteral("ok")] = true;
            obj[QStringLiteral("node_id")] = static_cast<qint64>(newNodeId);
            obj[QStringLiteral("node")] = model->saveNode(newNodeId);
            return obj;
        }));
        return;
    }

    // ---------------- GET/PATCH/DELETE /nodes/{id} ----------------
    if (segs.size() == 2 && segs[0] == "nodes") {
        quint32 nodeId = 0;
        if (!parseGraphId(segs[1], nodeId)) {
            fail("invalid_node_id", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        if (method == "GET") {
            sendResult(executeGraphOp([nodeId](CustomDataFlowGraphModel* model) -> QJsonObject {
                if (!model->nodeExists(nodeId)) {
                    return nodeNotFoundJson();
                }
                QJsonObject obj = model->saveNode(nodeId);
                obj[QStringLiteral("ok")] = true;
                return obj;
            }));
            return;
        }
        if (method == "PATCH") {
            // 属性补丁：internal-data 顶层键合并；remarks/muted/port-editable/title-color 直写
            bool hasInternal = body.contains(QStringLiteral("internal-data"));
            bool hasOther = false;
            static const char* kScalarKeys[] = {"remarks", "muted", "port-editable", "title-color"};
            for (const char* key : kScalarKeys) {
                if (body.contains(QLatin1String(key))) hasOther = true;
            }
            if (!body.contains(QStringLiteral("position")) && !hasInternal && !hasOther) {
                fail("nothing_to_patch", HTTPResponse::HTTP_BAD_REQUEST);
                return;
            }
            sendResult(executeGraphOp([nodeId, &body, hasInternal, hasOther](CustomDataFlowGraphModel* model) -> QJsonObject {
                if (!model->nodeExists(nodeId)) {
                    return nodeNotFoundJson();
                }
                const QJsonValue patchPos = body.value(QStringLiteral("position"));
                if (patchPos.isObject()) {
                    const QJsonObject posObj = patchPos.toObject();
                    model->setNodeData(nodeId, NodeRole::Position,
                                       QPointF(posObj.value(QStringLiteral("x")).toDouble(),
                                               posObj.value(QStringLiteral("y")).toDouble()));
                }
                if (hasInternal || hasOther) {
                    // 以 saveNode 为基底合并补丁，避免未携带字段的属性被意外重置
                    QJsonObject nodeJson = model->saveNode(nodeId);
                    if (hasInternal) {
                        QJsonObject merged = nodeJson.value(QStringLiteral("internal-data")).toObject();
                        const QJsonObject patch = body.value(QStringLiteral("internal-data")).toObject();
                        for (auto it = patch.begin(); it != patch.end(); ++it) {
                            merged.insert(it.key(), it.value());
                        }
                        nodeJson[QStringLiteral("internal-data")] = merged;
                    }
                    for (const char* key : kScalarKeys) {
                        if (body.contains(QLatin1String(key))) {
                            nodeJson[QLatin1String(key)] = body.value(QLatin1String(key));
                        }
                    }
                    if (!model->applySnapshotNodes(QJsonArray{nodeJson})) {
                        QJsonObject obj;
                        obj[QStringLiteral("ok")] = false;
                        obj[QStringLiteral("error")] = QStringLiteral("patch_rejected");
                        return obj;
                    }
                }
                QJsonObject obj = model->saveNode(nodeId);
                obj[QStringLiteral("ok")] = true;
                return obj;
            }));
            return;
        }
        if (method == "DELETE") {
            sendResult(executeGraphOp([nodeId](CustomDataFlowGraphModel* model) -> QJsonObject {
                if (!model->nodeExists(nodeId)) {
                    return nodeNotFoundJson();
                }
                model->deleteNode(nodeId);
                QJsonObject obj;
                obj[QStringLiteral("ok")] = true;
                return obj;
            }));
            return;
        }
        fail("method_not_allowed", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    // ---------------- POST /connections —— 创建连线 ----------------
    if (segs.size() == 1 && segs[0] == "connections") {
        if (method != "POST") {
            fail("method_not_allowed", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }
        quint32 outNodeId = 0;
        quint32 outPortIndex = 0;
        quint32 inNodeId = 0;
        quint32 inPortIndex = 0;
        if (!bodyId("out_node", "outNode", outNodeId)
            || !bodyId("out_port", "outPort", outPortIndex)
            || !bodyId("in_node", "inNode", inNodeId)
            || !bodyId("in_port", "inPort", inPortIndex)) {
            fail("missing_or_invalid_connection_fields", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        const ConnectionId cid{static_cast<NodeId>(outNodeId), static_cast<PortIndex>(outPortIndex),
                               static_cast<NodeId>(inNodeId), static_cast<PortIndex>(inPortIndex)};
        sendResult(executeGraphOp([cid](CustomDataFlowGraphModel* model) -> QJsonObject {
            if (!model->nodeExists(cid.outNodeId) || !model->nodeExists(cid.inNodeId)) {
                return nodeNotFoundJson();
            }
            const unsigned int outCount = model->nodeData(cid.outNodeId, NodeRole::OutPortCount).toUInt();
            const unsigned int inCount = model->nodeData(cid.inNodeId, NodeRole::InPortCount).toUInt();
            if (cid.outPortIndex >= outCount || cid.inPortIndex >= inCount) {
                QJsonObject obj;
                obj[QStringLiteral("ok")] = false;
                obj[QStringLiteral("error")] = QStringLiteral("port_out_of_range");
                obj[QStringLiteral("out_ports")] = static_cast<qint64>(outCount);
                obj[QStringLiteral("in_ports")] = static_cast<qint64>(inCount);
                return obj;
            }
            if (model->connectionExists(cid)) {
                QJsonObject obj;
                obj[QStringLiteral("ok")] = true;
                obj[QStringLiteral("already_connected")] = true;
                obj[QStringLiteral("connection")] = connectionToJson(cid);
                return obj;
            }
            if (!model->connectionPossible(cid)) {
                QJsonObject obj;
                obj[QStringLiteral("ok")] = false;
                obj[QStringLiteral("error")] = QStringLiteral("connection_rejected");
                obj[QStringLiteral("detail")] = QStringLiteral("端口类型不一致或端口已被占用（Many 策略除外）");
                return obj;
            }
            model->addConnection(cid);
            QJsonObject obj;
            obj[QStringLiteral("ok")] = true;
            obj[QStringLiteral("connection")] = connectionToJson(cid);
            return obj;
        }));
        return;
    }

    // ---------------- DELETE /connections/{out}/{outPort}/{in}/{inPort} ----------------
    if (segs.size() == 5 && segs[0] == "connections" && method == "DELETE") {
        quint32 ids[4] = {0, 0, 0, 0};
        bool ok = true;
        for (int i = 0; i < 4; ++i) {
            if (!parseGraphId(segs[i + 1], ids[i])) ok = false;
        }
        if (!ok) {
            fail("invalid_connection_id", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        const ConnectionId cid{static_cast<NodeId>(ids[0]), static_cast<PortIndex>(ids[1]),
                               static_cast<NodeId>(ids[2]), static_cast<PortIndex>(ids[3])};
        sendResult(executeGraphOp([cid](CustomDataFlowGraphModel* model) -> QJsonObject {
            if (!model->connectionExists(cid)) {
                QJsonObject obj;
                obj[QStringLiteral("ok")] = false;
                obj[QStringLiteral("error")] = QStringLiteral("connection_not_found");
                return obj;
            }
            model->deleteConnection(cid);
            QJsonObject obj;
            obj[QStringLiteral("ok")] = true;
            return obj;
        }));
        return;
    }

    fail("unknown_resource", HTTPResponse::HTTP_NOT_FOUND);
}

// ----------------------------------------------------------------------
// REST v1 计划任务（/api/v1/tasks）—— 模型层（ScheduledTaskModel）直接读写
// ----------------------------------------------------------------------

void RestApiService::handleTasksApi(HTTPServerRequest& request,
                                    HTTPServerResponse& response,
                                    const std::string& subPath) {
    const std::string method = request.getMethod();

    // 请求体：仅写方法读取（GET 忽略 body）
    QJsonObject body;
    if (method == "POST" || method == "PATCH" || method == "PUT") {
        if (!readJsonBody(request, response, body)) return;
    }

    // 子路径段
    std::vector<std::string> segs = splitSubPath(subPath);

    auto fail = [&response](const char* error, HTTPResponse::HTTPStatus status) {
        sendRestError(response, error, status);
    };
    auto sendResult = [&response](const QJsonObject& result) {
        sendRestResult(response, result, {"task_not_found"});
    };

    // 任务下标（数组下标段）：同 parseGraphId 的数字校验，仅上限位数不同
    auto parseIndex = [](const std::string& text, int& out) -> bool {
        unsigned long long value = 0;
        if (!parseNumericText(text, 9, value) || value > static_cast<unsigned long long>(INT_MAX)) {
            return false;
        }
        out = static_cast<int>(value);
        return true;
    };

    // ---------------- GET / POST / PUT /api/v1/tasks —— 集合端点 ----------------
    // 注意：handleRequest 传入的 subPath 已剥去 "/api/v1/tasks" 前缀，
    // 因此集合端点对应 segs.empty()，单任务端点对应 segs.size()==1（下标段）。
    if (segs.empty()) {
        // GET —— 列出全部
        if (method == "GET") {
            sendResult(executeTaskOp([](ScheduledTaskModel* model) -> QJsonObject {
                QJsonObject obj = model->toJson();
                obj[QStringLiteral("ok")] = true;
                obj[QStringLiteral("count")] = obj.value(QStringLiteral("tasks")).toArray().size();
                return obj;
            }));
            return;
        }
        // POST —— 新建任务（兼容完整/扁平两种写法）
        if (method == "POST") {
            sendResult(executeTaskOp([&body](ScheduledTaskModel* model) -> QJsonObject {
                // 兼容扁平写法：{address, host, port, osc_type, value, schedule_type, time, conditions, remarks}
                if (!body.contains(QStringLiteral("osc message"))) {
                    QJsonObject oscMsg;
                    oscMsg[QStringLiteral("address")] = body.value(QStringLiteral("address"));
                    oscMsg[QStringLiteral("host")] = body.value(QStringLiteral("host")).toString(QStringLiteral("127.0.0.1"));
                    oscMsg[QStringLiteral("port")] = body.value(QStringLiteral("port")).toInt(6001);
                    oscMsg[QStringLiteral("type")] = body.value(QStringLiteral("osc_type")).toString(body.value(QStringLiteral("type")).toString());
                    oscMsg[QStringLiteral("value")] = body.value(QStringLiteral("value"));
                    if (!oscMsg.value(QStringLiteral("address")).toString().trimmed().isEmpty()) {
                        body[QStringLiteral("osc message")] = oscMsg;
                    }
                }
                if (!body.contains(QStringLiteral("scheduled")) && body.contains(QStringLiteral("schedule_type"))) {
                    QJsonObject sched;
                    sched[QStringLiteral("type")] = body.value(QStringLiteral("schedule_type")).toString(QStringLiteral("once"));
                    sched[QStringLiteral("time")] = normalizeScheduledTime(body.value(QStringLiteral("time")).toString());
                    sched[QStringLiteral("Conditions")] = body.value(QStringLiteral("conditions")).toArray();
                    body[QStringLiteral("scheduled")] = sched;
                }
                // 完整结构写法同样容忍纯时刻 time（模型只认完整日期时间，REST 层统一归一化）
                normalizeScheduledTimeInObject(body);
                const int row = model->addTaskFromJson(body);
                if (row < 0) {
                    QJsonObject obj;
                    obj[QStringLiteral("ok")] = false;
                    obj[QStringLiteral("error")] = QStringLiteral("invalid_task");
                    obj[QStringLiteral("detail")] = QStringLiteral("需要 osc message.address 非空（或扁平 address 字段）");
                    return obj;
                }
                QJsonObject result;
                result[QStringLiteral("ok")] = true;
                result[QStringLiteral("index")] = row;
                result[QStringLiteral("task")] = model->toJson().value(QStringLiteral("tasks")).toArray().at(row);
                return result;
            }));
            return;
        }
        // PUT —— 整表替换（body = {"tasks":[...]}，同 fromJson）
        if (method == "PUT") {
            sendResult(executeTaskOp([&body](ScheduledTaskModel* model) -> QJsonObject {
                model->fromJson(body);
                QJsonObject result;
                result[QStringLiteral("ok")] = true;
                result[QStringLiteral("count")] = model->toJson().value(QStringLiteral("tasks")).toArray().size();
                return result;
            }));
            return;
        }
        fail("method_not_allowed", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    // ---------------- PATCH/DELETE /{index} ----------------
    if (segs.size() == 1) {
        int index = -1;
        if (!parseIndex(segs[0], index)) {
            fail("invalid_task_index", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        if (method == "PATCH") {
            if (body.isEmpty()) {
                fail("nothing_to_patch", HTTPResponse::HTTP_BAD_REQUEST);
                return;
            }
            sendResult(executeTaskOp([index, &body](ScheduledTaskModel* model) -> QJsonObject {
                if (index < 0 || index >= static_cast<int>(model->items().size())) {
                    QJsonObject obj;
                    obj[QStringLiteral("ok")] = false;
                    obj[QStringLiteral("error")] = QStringLiteral("task_not_found");
                    return obj;
                }
                // 兼容扁平写法（仅覆盖携带字段）：扁平 OSC 字段与现有 osc message 合并，
                // 扁平调度字段收拢为 scheduled 部分更新（updateTaskFromJson 内部做增量合并）
                QJsonObject patch = body;
                if (!patch.contains(QStringLiteral("osc message"))) {
                    const bool hasFlatOsc = patch.contains(QStringLiteral("address")) ||
                                            patch.contains(QStringLiteral("host")) ||
                                            patch.contains(QStringLiteral("port")) ||
                                            patch.contains(QStringLiteral("osc_type")) ||
                                            patch.contains(QStringLiteral("type")) ||
                                            patch.contains(QStringLiteral("value"));
                    if (hasFlatOsc) {
                        QJsonObject merged = model->toJson().value(QStringLiteral("tasks")).toArray().at(index).toObject()
                                                 .value(QStringLiteral("osc message")).toObject();
                        if (patch.contains(QStringLiteral("address"))) {
                            merged[QStringLiteral("address")] = patch.value(QStringLiteral("address"));
                        }
                        if (patch.contains(QStringLiteral("host"))) {
                            merged[QStringLiteral("host")] = patch.value(QStringLiteral("host"));
                        }
                        if (patch.contains(QStringLiteral("port"))) {
                            merged[QStringLiteral("port")] = patch.value(QStringLiteral("port"));
                        }
                        if (patch.contains(QStringLiteral("osc_type"))) {
                            merged[QStringLiteral("type")] = patch.value(QStringLiteral("osc_type"));
                        } else if (patch.contains(QStringLiteral("type"))) {
                            merged[QStringLiteral("type")] = patch.value(QStringLiteral("type"));
                        }
                        if (patch.contains(QStringLiteral("value"))) {
                            merged[QStringLiteral("value")] = patch.value(QStringLiteral("value"));
                        }
                        patch[QStringLiteral("osc message")] = merged;
                    }
                }
                if (!patch.contains(QStringLiteral("scheduled"))) {
                    QJsonObject sched;
                    if (patch.contains(QStringLiteral("schedule_type"))) {
                        sched[QStringLiteral("type")] = patch.value(QStringLiteral("schedule_type"));
                    }
                    if (patch.contains(QStringLiteral("time"))) {
                        sched[QStringLiteral("time")] = normalizeScheduledTime(patch.value(QStringLiteral("time")).toString());
                    }
                    if (patch.contains(QStringLiteral("conditions"))) {
                        sched[QStringLiteral("Conditions")] = patch.value(QStringLiteral("conditions")).toArray();
                    }
                    if (!sched.isEmpty()) {
                        patch[QStringLiteral("scheduled")] = sched;
                    }
                }
                // 完整结构写法的 scheduled.time 同样容忍纯时刻（归一化规则同上）
                normalizeScheduledTimeInObject(patch);
                if (!model->updateTaskFromJson(index, patch)) {
                    QJsonObject obj;
                    obj[QStringLiteral("ok")] = false;
                    obj[QStringLiteral("error")] = QStringLiteral("update_rejected");
                    return obj;
                }
                QJsonObject result;
                result[QStringLiteral("ok")] = true;
                result[QStringLiteral("task")] = model->toJson().value(QStringLiteral("tasks")).toArray().at(index);
                return result;
            }));
            return;
        }
        if (method == "DELETE") {
            sendResult(executeTaskOp([index](ScheduledTaskModel* model) -> QJsonObject {
                if (index < 0 || index >= static_cast<int>(model->items().size())) {
                    QJsonObject obj;
                    obj[QStringLiteral("ok")] = false;
                    obj[QStringLiteral("error")] = QStringLiteral("task_not_found");
                    return obj;
                }
                model->removeItem(index);
                QJsonObject obj;
                obj[QStringLiteral("ok")] = true;
                return obj;
            }));
            return;
        }
        fail("method_not_allowed", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    fail("unknown_resource", HTTPResponse::HTTP_NOT_FOUND);
}
