#include "HttpServer.hpp"
#include "ActionRegistry.h"
#include "RestApiService.hpp" // REST v1 独立服务（graph/tasks 已迁出，本类只做路由委托）
#include "../NodeWidget/CustomDataFlowGraphModel.h" // REST v1 节点图 API：主线程直接操作图模型
#include "../CalendarWidget/ScheduledTaskModel.hpp"
#include <QDebug>
#include <QJsonObject>
#include <QJsonDocument>
#include <QMetaObject>
#include <QCoreApplication>
#include <QJsonArray>
#include <QDateTime>
#include <QUuid>

#include "Common/Devices/StatusContainer/StatusContainer.h"
#include "Common/Devices/OSCSender/OSCSender.h"
#include "Common/AppConfig/ConfigManager.h"
#include "Common/AppConfig/ConstantDefines.h"
#include "Common/Log/LogRingBuffer.hpp"
#include "Common/AppConfig/OSCMessage.h"
#include "Common/Devices/MediaLibrary/MediaLibrary.h"
#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/Net/HTTPServerResponse.h>
#include <Poco/Net/NetException.h>
#include <Poco/Exception.h>
#include <Poco/Timespan.h>
#include <Poco/URI.h>
#include <Poco/FileStream.h>
#include <Poco/Path.h>
#include <Poco/StreamCopier.h>
#include <sstream>
#include <vector>
#include <algorithm>
#include <cctype>
#include <QMetaType>
#include <QFileInfo>
#include <QDir>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QUdpSocket>
Q_DECLARE_METATYPE(OSCMessage)
using namespace Poco::Net;
using namespace Poco;
using namespace Flow;

namespace {

void setDynamicCacheControl(HTTPServerResponse& response) {
    response.set("Cache-Control", "no-cache");
}

bool isBenignWebSocketDisconnect(const Poco::Exception& exc) {
    const std::string msg = exc.displayText();
    return msg.find("Connection reset by peer") != std::string::npos
        || msg.find("Broken pipe") != std::string::npos
        || msg.find("Connection aborted") != std::string::npos;
}

void logWebSocketPocoException(const char* context, const Poco::Exception& exc) {
    // Client closed / Wi‑Fi drop: expected noise, do not spam the log console.
    if (isBenignWebSocketDisconnect(exc)) {
        return;
    }
    qWarning() << context << exc.displayText().c_str();
}

/** @brief 解析并校验磁盘日志文件名，防止路径穿越 */
QString resolveLogFilePath(const QString& name)
{
    if (name.isEmpty()) {
        return {};
    }

    const QString base = QFileInfo(name.trimmed()).fileName();
    if (base.isEmpty() || base != name.trimmed()) {
        return {};
    }
    if (!base.startsWith(QStringLiteral("log")) || !base.endsWith(QStringLiteral(".txt"))) {
        return {};
    }
    if (base.contains(QLatin1Char('/')) || base.contains(QLatin1Char('\\'))) {
        return {};
    }

    QDir logsDir(AppConstants::LOGS_STORAGE_DIR);
    if (!logsDir.exists()) {
        return {};
    }

    const QString absPath = logsDir.absoluteFilePath(base);
    const QFileInfo info(absPath);
    if (!info.exists() || !info.isFile()) {
        return {};
    }

    const QString canonicalLogs = logsDir.canonicalPath();
    const QString canonicalFile = info.canonicalFilePath();
    if (canonicalFile.isEmpty() || !canonicalFile.startsWith(canonicalLogs)) {
        return {};
    }

    return canonicalFile;
}

/** @brief 解析并校验媒体库文件名，防止路径穿越 */
QString resolveMediaFilePath(const QString& name)
{
    if (name.isEmpty()) {
        return {};
    }

    const QString base = QFileInfo(name.trimmed()).fileName();
    if (base.isEmpty() || base != name.trimmed()) {
        return {};
    }
    if (base == QStringLiteral(".") || base == QStringLiteral("..")) {
        return {};
    }
    if (base.contains(QLatin1Char('/')) || base.contains(QLatin1Char('\\'))) {
        return {};
    }

    QDir mediaDir(AppConstants::MEDIA_LIBRARY_STORAGE_DIR);
    if (!mediaDir.exists()) {
        return {};
    }

    const QString absPath = mediaDir.absoluteFilePath(base);
    const QFileInfo info(absPath);
    if (!info.exists() || !info.isFile()) {
        return {};
    }

    const QString canonicalRoot = mediaDir.canonicalPath();
    const QString canonicalFile = info.canonicalFilePath();
    if (canonicalFile.isEmpty() || !canonicalFile.startsWith(canonicalRoot)) {
        return {};
    }

    return canonicalFile;
}

} // namespace

/** @brief WebSocket 超时：读侧周期醒来以便 forceClose；发送必须有上限，避免半开连接拖死广播线程 */
void configureWebSocketTimeouts(Poco::Net::WebSocket& ws)
{
    // 读超时：周期醒来以便连接被对端/本端关闭后能尽快退出循环（0=无限，会导致 stop 卡住）
    ws.setReceiveTimeout(Poco::Timespan(30, 0));
    // 发送超时：半开连接上阻塞上限（广播已离主线程，但仍需避免广播队列堆积）
    ws.setSendTimeout(Poco::Timespan(0, 500000)); // 500ms
}

// ===== WsSession =====
void WsSession::bindSocket(Poco::Net::WebSocket* ws)
{
    QMutexLocker locker(&_sendMutex);
    _ws = ws;
    _alive.store(true, std::memory_order_release);
}

void WsSession::clearSocket()
{
    QMutexLocker locker(&_sendMutex);
    _ws = nullptr;
    _alive.store(false, std::memory_order_release);
}

bool WsSession::send(const std::string& message)
{
    QMutexLocker locker(&_sendMutex);
    if (!_ws || !_alive.load(std::memory_order_relaxed)) {
        return false;
    }
    try {
        _ws->sendFrame(message.data(), (int)message.size(), WebSocket::FRAME_TEXT);
        return true;
    } catch (const Poco::Exception& e) {
        logWebSocketPocoException("WebSocket send failed:", e);
        _alive.store(false, std::memory_order_release);
        return false;
    }
}

bool WsSession::sendPong(const char* data, int len)
{
    QMutexLocker locker(&_sendMutex);
    if (!_ws || !_alive.load(std::memory_order_relaxed) || !data || len < 0) {
        return false;
    }
    try {
        _ws->sendFrame(data, len, WebSocket::FRAME_OP_PONG | WebSocket::FRAME_FLAG_FIN);
        return true;
    } catch (const Poco::Exception& e) {
        logWebSocketPocoException("WebSocket pong failed:", e);
        _alive.store(false, std::memory_order_release);
        return false;
    }
}

void WsSession::forceClose()
{
    QMutexLocker locker(&_sendMutex);
    _alive.store(false, std::memory_order_release);
    if (!_ws) {
        return;
    }
    try {
        _ws->shutdown();
    } catch (...) {
    }
    try {
        _ws->close();
    } catch (...) {
    }
    _ws = nullptr;
}

// ===== PageWebSocketHandler =====
PageWebSocketHandler::PageWebSocketHandler(NodeHttpServer& server)
    : _server(server) {}

void PageWebSocketHandler::handleRequest(HTTPServerRequest& request,
                                         HTTPServerResponse& response) {
    setDynamicCacheControl(response);
    auto session = std::make_shared<WsSession>();
    try {
        Poco::Net::WebSocket ws(request, response);
        configureWebSocketTimeouts(ws);
        session->bindSocket(&ws);
        _server.registerWebSocket(session);
        
        std::vector<char> chunk(65536);
        int flags = 0;
        int n = 0;
        std::string accum;
        for (;;) {
            try {
                n = ws.receiveFrame(chunk.data(), (int)chunk.size(), flags);
            } catch (const Poco::TimeoutException&) {
                // 读超时：继续等；若 stop()/forceClose() 已关掉套接字，下次会抛其它异常退出
                if (!session->alive()) {
                    break;
                }
                continue;
            }
            if (n <= 0 || (flags & WebSocket::FRAME_OP_BITMASK) == WebSocket::FRAME_OP_CLOSE) {
                break;
            }
            const int op = flags & WebSocket::FRAME_OP_BITMASK;
            if (op == WebSocket::FRAME_OP_PING) {
                if (!session->sendPong(chunk.data(), n)) {
                    break;
                }
                continue;
            }
            accum.append(chunk.data(), n);
            if (flags & WebSocket::FRAME_FLAG_FIN) {
                QByteArray payload(accum.data(), (int)accum.size());
                QJsonParseError err;
                QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
                if (err.error == QJsonParseError::NoError && doc.isObject()) {
                    QJsonObject obj = doc.object();
                    if (obj.contains("query") && obj["query"].isArray()) {
                        QJsonArray queries = obj["query"].toArray();
                        for (const auto& val : queries) {
                            QString addr = val.toString();
                            if (StatusContainer::instance()->contains(addr)) {
                                StatusItem item = StatusContainer::instance()->last(addr);
                                QJsonObject resp = item.toJsonObject();
                                std::string msg = QJsonDocument(resp).toJson(QJsonDocument::Compact).toStdString();
                                session->send(msg);
                            }
                        }
                    }
                    QString addr = obj.value("address").toString();
                    if (addr.isEmpty()) addr = obj.value("addr").toString();
                    if (!addr.isEmpty()) {
                        OSCMessage msg;
                        msg.host = "127.0.0.1";
                        msg.port = ConfigManager::instance().getExtraControlPort();
                        msg.address = addr;
                        // 【缺省值语义对齐 OSC（2026-11-12 WS 实测修复）】
                        // value 键缺失或显式 null 时不赋值，保持 OSCMessage
                        // 默认 invalid QVariant——与 OSC UDP 无参消息同语义。
                        // 此前 obj["value"] 走 non-const operator[]：缺失键
                        // 插入 QJsonValue(Type=Null)（QJsonValue 默认构造
                        // 是 Null 非 Undefined），toVariant() 返回
                        // QVariant::fromValue(nullptr)——isValid()==true 但
                        // toBool()==false，把 /play 无参命令打成 /stop 分支
                        //（msOnTimelineCommand 的 !payload.isValid() 判断
                        // 落空，播放命令静默变停止）。
                        if (obj.contains("value") && !obj["value"].isNull())
                            msg.value = obj["value"].toVariant();
                        QMetaObject::invokeMethod(StatusContainer::instance(),
                                                  "parseOSC",
                                                  Qt::QueuedConnection,
                                                  Q_ARG(OSCMessage, msg));
                    }
                }
                accum.clear();
            }
        }
        
        _server.unregisterWebSocket(session);
        session->clearSocket();
    } catch (const Poco::Net::WebSocketException& exc) {
        _server.unregisterWebSocket(session);
        session->clearSocket();
        // 日志记录异常
        qWarning() << "WebSocket Exception: " << exc.displayText().c_str();
        switch (exc.code()) {
        case WebSocket::WS_ERR_HANDSHAKE_UNSUPPORTED_VERSION:
            response.set("Sec-WebSocket-Version", WebSocket::WEBSOCKET_VERSION);
            // fallthrough
        case WebSocket::WS_ERR_NO_HANDSHAKE:
        case WebSocket::WS_ERR_HANDSHAKE_NO_VERSION:
        case WebSocket::WS_ERR_HANDSHAKE_NO_KEY:
            setDynamicCacheControl(response);
            response.setStatusAndReason(HTTPResponse::HTTP_BAD_REQUEST);
            response.setContentLength(0);
            response.send();
            break;
        }
    } catch (const Poco::Exception& exc) {
        _server.unregisterWebSocket(session);
        session->clearSocket();
        logWebSocketPocoException("WebSocket Poco Exception:", exc);
    }
}

// ===== StaticRequestHandler =====
void StaticRequestHandler::sendJsonResponse(HTTPServerResponse& response, const std::string& json, HTTPResponse::HTTPStatus status) {
    response.setStatus(status);
    response.setContentType("application/json; charset=utf-8");
    setDynamicCacheControl(response);
    std::ostream& ostr = response.send();
    ostr << json;
}

void StaticRequestHandler::handleApiCommand(HTTPServerRequest& request, HTTPServerResponse& response) {
    // 函数级注释：接收前端发送的 {addr/address, value} JSON，构建 OSCMessage 并交由 ExternalControler 处理
    try {
        std::istream& in = request.stream();
        std::ostringstream body;
        StreamCopier::copyStream(in, body);
        const QByteArray payload = QByteArray::fromStdString(body.str());
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"invalid_json\"}", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        const QJsonObject obj = doc.object();
        const QString addr = obj.value("addr").toString(obj.value("address").toString());
        if (addr.isEmpty()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"missing_addr\"}", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        QVariant value;
        const QJsonValue v = obj.value("value");
        if (v.isBool()) value = v.toBool();
        else if (v.isDouble()) value = v.toDouble();
        else if (v.isString()) value = v.toString();
        else if (v.isNull()) value = QVariant();
        else {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"unsupported_value_type\"}", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }

        OSCMessage msg;
        msg.host = "127.0.0.1";
        msg.port = ConfigManager::instance().getExtraControlPort();
        msg.address = addr;
        msg.value = value;
        // auto* controller = ExternalControler::instance();
        qRegisterMetaType<OSCMessage>("OSCMessage");
        QMetaObject::invokeMethod(StatusContainer::instance(),
                                  "parseOSC",
                                  Qt::QueuedConnection,
                                  Q_ARG(OSCMessage, msg));

        sendJsonResponse(response, "{\"ok\":true}");
    } catch (const Poco::Exception& e) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
    }
}

void StaticRequestHandler::handleApiAuthSetting(HTTPServerRequest& request, HTTPServerResponse& response) {
    // 函数级注释：校验设置页访问密码（POST JSON: {"password":"..."}）
    if (request.getMethod() != "POST") {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    try {
        std::istream& in = request.stream();
        std::ostringstream body;
        StreamCopier::copyStream(in, body);
        const QByteArray payload = QByteArray::fromStdString(body.str());

        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"invalid_json\"}", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }

        const QJsonObject obj = doc.object();
        const QString input = obj.value("password").toString();
        const QString expected = ConfigManager::instance().getWebAccessPassword();

        if (expected.isEmpty() || input == expected) {
            sendJsonResponse(response, "{\"ok\":true}", HTTPResponse::HTTP_OK);
            return;
        }

        // 密码错误用 200 + ok:false：属于业务校验失败，避免浏览器控制台刷 401 红字
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"unauthorized\"}", HTTPResponse::HTTP_OK);
    } catch (const Poco::Exception& e) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
    }
}

void StaticRequestHandler::handleApiExec(HTTPServerRequest& request, HTTPServerResponse& response, const std::string& cmd) {
    // 函数级注释：执行命令API（示例），回显请求参数，便于前端联调
    URI uri(request.getURI());
    std::string path = uri.getPath();
    // 函数级注释：使用 qDebug 打印请求与返回内容（便于调试）
    {
        const QString json = QString("{\"ok\":true,\"path\":\"%1\",\"query\":\"%2\"}")
            .arg(QString::fromStdString(path),
                 QString::fromStdString(cmd));

    }
    std::ostringstream oss;
    oss << "{\"ok\":true,\"path\":\"" << path << "\",\"query\":\"" << cmd << "\"}";
    sendJsonResponse(response, oss.str());
}

void StaticRequestHandler::handleLayoutSave(HTTPServerRequest& request, HTTPServerResponse& response) {
    // 函数级注释：接收前端提交的布局JSON，保存到服务器内存并同步动作库 used 标记
    try {
        std::istream& in = request.stream();
        std::ostringstream body;
        StreamCopier::copyStream(in, body);
        const QByteArray payload = QByteArray::fromStdString(body.str());
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            _server.applyLayoutSave(doc.object());
        }
        sendJsonResponse(response, "{\"ok\":true}");
    } catch (const Poco::Exception& e) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
    }
}

void StaticRequestHandler::handleLayoutLoad(HTTPServerRequest& request, HTTPServerResponse& response) {
    Q_UNUSED(request);
    QJsonObject obj = _server.save();
    if (!obj.isEmpty()) {
        QJsonDocument doc(obj);
        sendJsonResponse(response, doc.toJson(QJsonDocument::Compact).toStdString(), HTTPResponse::HTTP_OK);
        return;
    }
    sendJsonResponse(response, "{\"ok\":true,\"items\":[]}");
}

void StaticRequestHandler::handleActions(HTTPServerRequest& request, HTTPServerResponse& response, const std::string& subPath)
{
    const std::string method = request.getMethod();
    auto& registry = _server.actionRegistry();

    auto readBodyObject = [&request]() -> QJsonObject {
        std::istream& in = request.stream();
        std::ostringstream body;
        StreamCopier::copyStream(in, body);
        const QByteArray payload = QByteArray::fromStdString(body.str());
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(payload, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            return {};
        }
        return doc.object();
    };

    if (subPath == "patch" && method == "POST") {
        try {
            const QJsonObject body = readBodyObject();
            const QString entity = body.value(QStringLiteral("entity")).toString().trimmed();
            if (entity.isEmpty()) {
                sendJsonResponse(response, "{\"ok\":false,\"error\":\"missing_entity\"}", HTTPResponse::HTTP_BAD_REQUEST);
                return;
            }
            const bool ok = _server.patchAction(entity, body);
            QJsonObject json;
            json[QStringLiteral("ok")] = ok;
            if (!ok) {
                json[QStringLiteral("error")] = QStringLiteral("not_found");
                sendJsonResponse(response, QJsonDocument(json).toJson(QJsonDocument::Compact).toStdString(), HTTPResponse::HTTP_NOT_FOUND);
                return;
            }
            json[QStringLiteral("item")] = registry.findByEntity(entity);
            sendJsonResponse(response, QJsonDocument(json).toJson(QJsonDocument::Compact).toStdString());
        } catch (const Poco::Exception& e) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
        }
        return;
    }

    if (subPath == "remove" && method == "POST") {
        try {
            const QJsonObject body = readBodyObject();
            const QString entity = body.value(QStringLiteral("entity")).toString().trimmed();
            if (entity.isEmpty()) {
                sendJsonResponse(response, "{\"ok\":false,\"error\":\"missing_entity\"}", HTTPResponse::HTTP_BAD_REQUEST);
                return;
            }
            const bool ok = _server.removeAction(entity);
            QJsonObject json;
            json[QStringLiteral("ok")] = ok;
            if (!ok) {
                json[QStringLiteral("error")] = QStringLiteral("not_found");
                sendJsonResponse(response, QJsonDocument(json).toJson(QJsonDocument::Compact).toStdString(), HTTPResponse::HTTP_NOT_FOUND);
                return;
            }
            sendJsonResponse(response, QJsonDocument(json).toJson(QJsonDocument::Compact).toStdString());
        } catch (const Poco::Exception& e) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
        }
        return;
    }

    if (!subPath.empty()) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
        return;
    }

    if (method == "GET") {
        QJsonObject json;
        json[QStringLiteral("ok")] = true;
        json[QStringLiteral("items")] = registry.all();
        QJsonDocument doc(json);
        sendJsonResponse(response, doc.toJson(QJsonDocument::Compact).toStdString());
        return;
    }
    if (method == "POST") {
        try {
            const QJsonObject body = readBodyObject();
            const QString entity = _server.addAction(body);
            if (entity.isEmpty()) {
                sendJsonResponse(response, "{\"ok\":false,\"error\":\"missing_entity\"}", HTTPResponse::HTTP_BAD_REQUEST);
                return;
            }
            QJsonObject json;
            json[QStringLiteral("ok")] = true;
            json[QStringLiteral("entity")] = entity;
            json[QStringLiteral("item")] = registry.findByEntity(entity);
            QJsonDocument out(json);
            sendJsonResponse(response, out.toJson(QJsonDocument::Compact).toStdString());
        } catch (const Poco::Exception& e) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
        }
        return;
    }
    sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
}

void StaticRequestHandler::handleStaticFile(HTTPServerRequest& request, HTTPServerResponse& response, const std::string& path) {
    if (path.empty() || path == "/") {
        // 优先尝试返回文档根目录下的 index.html
        Poco::Path base(_docRoot);
        base.makeDirectory();
        Poco::Path indexPath(base);
        indexPath.append("index.html");
        Poco::File indexFile(indexPath);
        if (indexFile.exists() && !indexFile.isDirectory()) {
            response.setStatus(HTTPResponse::HTTP_OK);
            response.setContentType("text/html; charset=utf-8");
            response.set("Cache-Control", "no-cache");
            std::ostream& ostr = response.send();
            Poco::FileInputStream fis(indexFile.path());
            Poco::StreamCopier::copyStream(fis, ostr);
            return;
        }

        // 回退：返回内置首页
        const std::string html = builtInIndexHtml();
        response.setStatus(HTTPResponse::HTTP_OK);
        response.setContentType("text/html; charset=utf-8");
        response.set("Cache-Control", "no-cache");
        std::ostream& ostr = response.send();
        ostr << html;
        return;
    }

    // 防御：禁止路径穿越，计算基于文档根的安全路径
    Path base(_docRoot);
    base.makeDirectory();
    // 去掉前导斜杠
    std::string rel = path;
    if (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) rel.erase(0, 1);
    // 禁止使用 .. 穿越
    if (rel.find("..") != std::string::npos) {
        response.setStatus(HTTPResponse::HTTP_FORBIDDEN);
        setDynamicCacheControl(response);
        std::ostream& ostr = response.send();
        ostr << "403 Forbidden";
        return;
    }
    Path relPath(rel);
    if (relPath.isAbsolute()) {
        response.setStatus(HTTPResponse::HTTP_FORBIDDEN);
        setDynamicCacheControl(response);
        std::ostream& ostr = response.send();
        ostr << "403 Forbidden";
        return;
    }
    Path absPath(base);
    absPath.append(relPath);

    // 确保仍在 docRoot 下（前缀匹配）
    std::string absStr = absPath.toString();
    std::string baseStr = base.toString();
    // 统一大小写以适配 Windows 驱动器大小写差异
    std::transform(absStr.begin(), absStr.end(), absStr.begin(), ::tolower);
    std::transform(baseStr.begin(), baseStr.end(), baseStr.begin(), ::tolower);
    if (absStr.compare(0, baseStr.size(), baseStr) != 0) {
        response.setStatus(HTTPResponse::HTTP_FORBIDDEN);
        setDynamicCacheControl(response);
        std::ostream& ostr = response.send();
        ostr << "403 Forbidden";
        return;
    }

    File file(absPath);
    if (!file.exists() || file.isDirectory()) {
        response.setStatus(HTTPResponse::HTTP_NOT_FOUND);
        setDynamicCacheControl(response);
        std::ostream& ostr = response.send();
        ostr << "404 Not Found";
        return;
    }

    // 读取文件并发送（带缓存/ETag）
    std::string ext = absPath.getExtension();

    const std::string ifNoneMatch = request.get("If-None-Match", "");
    const std::string sizeStr = std::to_string(file.getSize());
    const std::string mtimeStr = std::to_string((long long)file.getLastModified().epochTime());
    const std::string etag = "\"" + sizeStr + "-" + mtimeStr + "\"";

    response.set("ETag", etag);

    const bool isServiceWorker = (rel == "service-worker.js");
    if (isServiceWorker) {
        response.set("Service-Worker-Allowed", "/");
        response.set("Cache-Control", "no-cache");
    } else if (ext == "html" || ext == "htm") {
        response.set("Cache-Control", "no-cache");
    } else {
        response.set("Cache-Control", "public, max-age=31536000, immutable");
    }

    if (!ifNoneMatch.empty() && ifNoneMatch == etag) {
        response.setStatus(HTTPResponse::HTTP_NOT_MODIFIED);
        response.setContentLength(0);
        response.send();
        return;
    }

    response.setStatus(HTTPResponse::HTTP_OK);
    response.setContentType(guessContentType(ext));
    response.setContentLength(file.getSize());

    std::ostream& ostr = response.send();
    FileInputStream fis(file.path());
    StreamCopier::copyStream(fis, ostr);
}

void StaticRequestHandler::handleApiLogs(HTTPServerRequest& request, HTTPServerResponse& response, const std::string& subPath)
{
    URI uri(request.getURI());
    const std::string query = uri.getQuery();

    if (subPath == "files") {
        if (request.getMethod() != "GET") {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }

        QDir logsDir(AppConstants::LOGS_STORAGE_DIR);
        QJsonArray items;
        if (logsDir.exists()) {
            const QStringList names = logsDir.entryList(
                QStringList{QStringLiteral("log*.txt")},
                QDir::Files,
                QDir::Time | QDir::Reversed);

            for (const QString& name : names) {
                const QFileInfo info(logsDir.absoluteFilePath(name));
                if (!info.isFile()) {
                    continue;
                }
                QJsonObject item;
                item[QStringLiteral("name")] = name;
                item[QStringLiteral("size")] = static_cast<double>(info.size());
                item[QStringLiteral("modified")] = info.lastModified().toString(Qt::ISODate);
                items.append(item);
            }
        }

        QJsonObject payload;
        payload[QStringLiteral("ok")] = true;
        payload[QStringLiteral("items")] = items;
        payload[QStringLiteral("count")] = items.size();
        payload[QStringLiteral("dir")] = AppConstants::LOGS_STORAGE_DIR;

        QJsonDocument doc(payload);
        sendJsonResponse(response, doc.toJson(QJsonDocument::Compact).toStdString());
        return;
    }

    if (subPath == "download") {
        if (request.getMethod() != "GET") {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }

        const std::string fileParam = parseQueryParam(query, "file");
        const QString filePath = resolveLogFilePath(QString::fromStdString(fileParam));
        if (filePath.isEmpty()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"file_not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
            return;
        }

        Poco::File file(filePath.toStdString());
        if (!file.exists() || !file.isFile()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"file_not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
            return;
        }

        response.setStatus(HTTPResponse::HTTP_OK);
        response.setContentType("text/plain; charset=utf-8");
        setDynamicCacheControl(response);
        response.setContentLength(file.getSize());
        response.set("Content-Disposition",
                       "attachment; filename=\"" + QFileInfo(filePath).fileName().toStdString() + "\"");

        std::ostream& ostr = response.send();
        Poco::FileInputStream fis(file.path());
        StreamCopier::copyStream(fis, ostr);
        return;
    }

    if (subPath != "tail") {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
        return;
    }

    if (request.getMethod() != "GET") {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    int limit = 200;
    QString levelFilter = QStringLiteral("All");
    qint64 sinceSeq = 0;

    const std::string limitStr = parseQueryParam(query, "limit");
    if (!limitStr.empty()) {
        bool ok = false;
        const int parsed = QString::fromStdString(limitStr).toInt(&ok);
        if (ok) {
            limit = parsed;
        }
    }

    const std::string levelStr = parseQueryParam(query, "level");
    if (!levelStr.empty()) {
        levelFilter = QString::fromStdString(levelStr);
    }

    const std::string sinceStr = parseQueryParam(query, "since");
    if (!sinceStr.empty()) {
        bool ok = false;
        const qint64 parsed = QString::fromStdString(sinceStr).toLongLong(&ok);
        if (ok) {
            sinceSeq = parsed;
        }
    }

    const QJsonArray items = LogRingBuffer::instance().tail(limit, levelFilter, sinceSeq);
    QJsonObject payload;
    payload[QStringLiteral("ok")] = true;
    payload[QStringLiteral("items")] = items;
    payload[QStringLiteral("count")] = items.size();

    QJsonDocument doc(payload);
    sendJsonResponse(response, doc.toJson(QJsonDocument::Compact).toStdString());
}

void StaticRequestHandler::handleApiMedia(HTTPServerRequest& request, HTTPServerResponse& response, const std::string& subPath)
{
    URI uri(request.getURI());
    const std::string query = uri.getQuery();

    if (subPath == "files") {
        if (request.getMethod() != "GET") {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }

        QDir mediaDir(AppConstants::MEDIA_LIBRARY_STORAGE_DIR);
        QJsonArray items;
        if (mediaDir.exists()) {
            const QStringList names = mediaDir.entryList(QDir::Files, QDir::Time | QDir::Reversed);
            for (const QString& name : names) {
                const QFileInfo info(mediaDir.absoluteFilePath(name));
                if (!info.isFile()) {
                    continue;
                }
                QJsonObject item;
                item[QStringLiteral("name")] = name;
                item[QStringLiteral("size")] = static_cast<double>(info.size());
                item[QStringLiteral("modified")] = info.lastModified().toString(Qt::ISODate);
                items.append(item);
            }
        }

        QJsonObject payload;
        payload[QStringLiteral("ok")] = true;
        payload[QStringLiteral("items")] = items;
        payload[QStringLiteral("count")] = items.size();
        payload[QStringLiteral("dir")] = AppConstants::MEDIA_LIBRARY_STORAGE_DIR;

        QJsonDocument doc(payload);
        sendJsonResponse(response, doc.toJson(QJsonDocument::Compact).toStdString());
        return;
    }

    if (subPath == "download") {
        if (request.getMethod() != "GET") {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }

        const std::string fileParam = parseQueryParam(query, "file");
        const QString filePath = resolveMediaFilePath(QString::fromStdString(fileParam));
        if (filePath.isEmpty()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"file_not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
            return;
        }

        Poco::File file(filePath.toStdString());
        if (!file.exists() || !file.isFile()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"file_not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
            return;
        }

        Poco::Path p(filePath.toStdString());
        response.setStatus(HTTPResponse::HTTP_OK);
        response.setContentType(guessContentType(p.getExtension()));
        setDynamicCacheControl(response);
        response.setContentLength(file.getSize());
        response.set("Content-Disposition",
                       "attachment; filename=\"" + p.getFileName() + "\"");

        std::ostream& ostr = response.send();
        Poco::FileInputStream fis(file.path());
        StreamCopier::copyStream(fis, ostr);
        return;
    }

    sendJsonResponse(response, "{\"ok\":false,\"error\":\"not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
}

void StaticRequestHandler::handleRequest(HTTPServerRequest& request,
                                         HTTPServerResponse& response) {
    try {
        URI uri(request.getURI());
        std::string path = uri.getPath();

        // 路由分发
        if (path == "/api/auth/setting") {
            handleApiAuthSetting(request, response);
        } else if (path == "/api/command") {
            handleApiCommand(request, response);
        } else if (path.rfind("/api/exec", 0) == 0) {
            handleApiExec(request, response, uri.getQuery());
        } else if (path == "/api/layout/save") {
            handleLayoutSave(request, response);
        } else if (path == "/api/layout/load") {
            handleLayoutLoad(request, response);
        } else if (path == "/api/actions") {
            handleActions(request, response, "");
        } else if (path.rfind("/api/actions/", 0) == 0) {
            const std::string subPath = path.substr(std::string("/api/actions/").size());
            handleActions(request, response, subPath);
        } else if (path == "/api/upload/media") {
            handleUploadMedia(request, response);
        } else if (path == "/api/upload/flow") {
            handleUploadFlow(request, response);
        } else if (path == "/api/download/current_flow") {
            handleDownloadCurrentFlow(request, response);
        } else if (path == "/api/info/current_flow") {
            handleGetCurrentFlowInfo(request, response);
        } else if (path == "/api/info/app") {
            handleGetAppInfo(request, response);
        } else if (path.rfind("/api/logs/", 0) == 0) {
            const std::string subPath = path.substr(std::string("/api/logs/").size());
            handleApiLogs(request, response, subPath);
        } else if (path.rfind("/api/v1/", 0) == 0) {
            // REST v1（graph/tasks）：委托 RestApiService（独立服务类）。
            // 未装配（Runtime）或 Settings 开关关闭 → 404 rest_api_disabled
            if (!_server.handleRestApi(request, response, path)) {
                sendJsonResponse(response, "{\"ok\":false,\"error\":\"unknown_resource\"}", HTTPResponse::HTTP_NOT_FOUND);
            }
        } else if (path.rfind("/api/media/", 0) == 0) {
            const std::string subPath = path.substr(std::string("/api/media/").size());
            handleApiMedia(request, response, subPath);
        } else {
            handleStaticFile(request, response, path);
        }
    } catch (const Poco::Exception& e) {
        response.setStatus(HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
        setDynamicCacheControl(response);
        std::ostream& ostr = response.send();
        ostr << "500 Internal Server Error: " << e.displayText();
    } catch (const std::exception& e) {
        response.setStatus(HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
        setDynamicCacheControl(response);
        std::ostream& ostr = response.send();
        ostr << "500 Internal Server Error: " << e.what();
    }
}

// 函数级注释：解析查询参数中指定键的值（简单实现，不处理重复键）
std::string StaticRequestHandler::parseQueryParam(const std::string& query, const std::string& key) {
    if (query.empty() || key.empty()) return "";
    std::string k = key + "=";
    auto pos = query.find(k);
    if (pos == std::string::npos) return "";
    pos += k.size();
    auto end = query.find('&', pos);
    std::string val = end == std::string::npos ? query.substr(pos) : query.substr(pos, end - pos);
    // URL 解码（简化，仅处理 %20 和 + 为空格）
    std::string out;
    out.reserve(val.size());
    for (size_t i = 0; i < val.size(); ++i) {
        if (val[i] == '+') out.push_back(' ');
        else if (val[i] == '%' && i + 2 < val.size()) {
            std::string hex = val.substr(i + 1, 2);
            char c = (char)strtol(hex.c_str(), nullptr, 16);
            out.push_back(c);
            i += 2;
        } else {
            out.push_back(val[i]);
        }
    }
    return out;
}

// 函数级注释：对文件名进行安全过滤，移除路径分隔与非法字符
std::string StaticRequestHandler::sanitizeFilename(const std::string& name) {
    std::string n;
    n.reserve(name.size());
    for (char ch : name) {
        if (ch == '/' || ch == '\\') continue;
        if (ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') continue;
        if ((unsigned char)ch < 32) continue;
        n.push_back(ch);
    }
    // 防止 .. 穿越
    if (n == "..") n = "";
    return n;
}

// 函数级注释：处理媒体文件上传（以二进制流写入到文档根 uploads/media）
void StaticRequestHandler::handleUploadMedia(HTTPServerRequest& request, HTTPServerResponse& response) {
    try {
        if (request.getMethod() != "POST") {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }
        URI uri(request.getURI());
        const std::string rawName = parseQueryParam(uri.getQuery(), "filename");
        const std::string safeName = sanitizeFilename(rawName);
        if (safeName.empty()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"missing_or_invalid_filename\"}", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        // 目标目录：使用应用常量 MEDIA_LIBRARY_STORAGE_DIR
        const QString mediaDir = AppConstants::MEDIA_LIBRARY_STORAGE_DIR;
        QDir().mkpath(mediaDir);
        const QString qFilePath = QDir(mediaDir).filePath(QString::fromStdString(safeName));
        const std::string absPath = qFilePath.toStdString();
        // 写入文件：必须 out|trunc|binary，否则同名较短文件覆盖后会残留旧尾部数据
        std::istream& in = request.stream();
        Poco::FileOutputStream fos(absPath, std::ios::out | std::ios::trunc | std::ios::binary);
        Poco::StreamCopier::copyStream(in, fos);
        fos.close();
        // 上传完成：队列投递到主线程统一处理（刷新媒体库入库 + 视频按需转码），避免 HTTP 线程跨线程操作模型
        // 【2026-12-02】transcode 查询参数：original=保持原格式 / hap5=转码 HAP5；
        // 【2026-12-03】fap=转码并封装 .fap（Flow 专用格式）；
        // 缺省=follow（按编辑器设置，ask=不动文件）。与媒体库导入弹窗同一套转码链
        const std::string transcode = parseQueryParam(uri.getQuery(), "transcode");
        int importIntent = 0; // FollowSettings
        if (Poco::icompare(transcode, "original") == 0) importIntent = 1; // KeepOriginal
        else if (Poco::icompare(transcode, "hap5") == 0) importIntent = 2; // ForceHap5
        else if (Poco::icompare(transcode, "fap") == 0) importIntent = 3; // ForceFap
        QMetaObject::invokeMethod(MediaLibrary::instance(),
                                  "handleExternalImport",
                                  Qt::QueuedConnection,
                                  Q_ARG(QString, qFilePath),
                                  Q_ARG(int, importIntent));
        // 返回
        std::ostringstream oss;
        oss << "{\"ok\":true,\"path\":\"" << absPath << "\"}";
        sendJsonResponse(response, oss.str());
    } catch (const Poco::Exception& e) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
    } catch (const std::exception& e) {
        sendJsonResponse(response, std::string("{\"ok\":false,\"error\":\"") + e.what() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
    }
}

// 函数级注释：处理.flow项目文件上传（限制扩展名为.flow）
void StaticRequestHandler::handleUploadFlow(HTTPServerRequest& request, HTTPServerResponse& response) {
    try {
        if (request.getMethod() != "POST") {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
            return;
        }
        URI uri(request.getURI());
        const std::string rawName = parseQueryParam(uri.getQuery(), "filename");
        const std::string safeName = sanitizeFilename(rawName);
        if (safeName.empty()) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"missing_or_invalid_filename\"}", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        Poco::Path tmp(safeName);
        if (Poco::icompare(tmp.getExtension(), "flow") != 0) {
            sendJsonResponse(response, "{\"ok\":false,\"error\":\"invalid_extension\"}", HTTPResponse::HTTP_BAD_REQUEST);
            return;
        }
        // 目标目录：使用应用常量 MEDIA_LIBRARY_FLOW_DIR（取消 docRoot/uploads/projects 双份保存）
        const QString mediaDir = AppConstants::MEDIA_LIBRARY_FLOW_DIR;
        QDir().mkpath(mediaDir);
        const QString qFilePath = QDir(mediaDir).filePath(QString::fromStdString(safeName));
        const std::string absPath = qFilePath.toStdString();
        // 写入文件：必须 out|trunc|binary，否则同名较短文件覆盖后会残留旧尾部数据，
        // 解析时表现为 "garbage at the end of the document"
        std::istream& in = request.stream();
        Poco::FileOutputStream fos(absPath, std::ios::out | std::ios::trunc | std::ios::binary);
        Poco::StreamCopier::copyStream(in, fos);
        fos.close();

        // 通知主窗口加载文件
        _server.notifyFlowFileUploaded(qFilePath);
        // 返回
        std::ostringstream oss;
        oss << "{\"ok\":true,\"path\":\"" << absPath << "\"}";
        sendJsonResponse(response, oss.str());
    } catch (const Poco::Exception& e) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"" + e.displayText() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
    } catch (const std::exception& e) {
        sendJsonResponse(response, std::string("{\"ok\":false,\"error\":\"") + e.what() + "\"}", HTTPResponse::HTTP_INTERNAL_SERVER_ERROR);
    }
}

// 函数级注释：下载当前Flow文件（取最近文件列表首项）
void StaticRequestHandler::handleDownloadCurrentFlow(HTTPServerRequest& request, HTTPServerResponse& response) {
    if (request.getMethod() != "GET") {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    QString recentFile = ConfigManager::instance().getCurrentFlowPath();
    if (recentFile.isEmpty()) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"no_file_running\"}", HTTPResponse::HTTP_NOT_FOUND);
        return;
    }

 
    Poco::File file(recentFile.toStdString());
    if (!file.exists() || !file.isFile()) {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"file_not_found\"}", HTTPResponse::HTTP_NOT_FOUND);
        return;
    }

    response.setStatus(HTTPResponse::HTTP_OK);
    response.setContentType("application/octet-stream");
    setDynamicCacheControl(response);

    // Set filename in Content-Disposition
    Poco::Path p(recentFile.toStdString());
    std::string filename = p.getFileName();
    response.set("Content-Disposition", "attachment; filename=\"" + filename + "\"");

    std::ostream& ostr = response.send();
    Poco::FileInputStream fis(file.path());
    Poco::StreamCopier::copyStream(fis, ostr);
}

// 函数级注释：获取当前Flow文件信息（返回JSON）
void StaticRequestHandler::handleGetCurrentFlowInfo(HTTPServerRequest& request, HTTPServerResponse& response) {
    if (request.getMethod() != "GET") {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"no_file_running\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    QString recentFile = ConfigManager::instance().getCurrentFlowPath();
    QJsonObject json;
    
    if (recentFile.isEmpty()) {
        json["ok"] = false;
        json["error"] = "no_recent_file";
    } else {
        QString filePath = recentFile;
        Poco::File file(filePath.toStdString());
        if (!file.exists() || !file.isFile()) {
            json["ok"] = false;
            json["error"] = "file_not_found";
        } else {
            json["ok"] = true;
            json["path"] = filePath;
            json["filename"] = QFileInfo(filePath).fileName();
        }
    }
    
    QJsonDocument doc(json);
    sendJsonResponse(response, doc.toJson(QJsonDocument::Compact).toStdString());
}

// 函数级注释：返回软件名称与版本（与 ConstantDefines.h / 关于窗口同源）
void StaticRequestHandler::handleGetAppInfo(HTTPServerRequest& request, HTTPServerResponse& response) {
    if (request.getMethod() != "GET") {
        sendJsonResponse(response, "{\"ok\":false,\"error\":\"method_not_allowed\"}", HTTPResponse::HTTP_METHOD_NOT_ALLOWED);
        return;
    }

    QJsonObject json;
    json["ok"] = true;
    json["name"] = AppConstants::PRODUCT_NAME;
    json["version"] = QStringLiteral(PRODUCT_VERSION);
    QJsonDocument doc(json);
    sendJsonResponse(response, doc.toJson(QJsonDocument::Compact).toStdString());
}

std::string StaticRequestHandler::guessContentType(const std::string& ext) {
    if (ext == "html" || ext == "htm") return "text/html; charset=utf-8";
    if (ext == "css") return "text/css";
    if (ext == "js") return "application/javascript";
    if (ext == "json") return "application/json";
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "gif") return "image/gif";
    if (ext == "svg") return "image/svg+xml";
    return "application/octet-stream";
}

std::string StaticRequestHandler::builtInIndexHtml() {
    std::ostringstream ss;
    // 【i18n】StaticRequestHandler 非 QObject 派生，走 QCoreApplication::translate；
    // HTML 骨架不动，仅正文两段用户可见句子走翻译（context=HttpServer）
    ss <<
        "<!doctype html><html><head><meta charset='utf-8'/>"
        "<title>FLOW HTTP Server</title>"
        "<style>body{font-family:Segoe UI,Arial; margin:40px;}h1{color:#2b6cb0;}code{background:#f6f8fa;padding:2px 4px;border-radius:4px;}</style>"
        "</head><body>"
        "<h1>FLOW HTTP Server</h1>"
        "<p>"
        << QCoreApplication::translate("HttpServer",
            "服务器正在运行。你可以将静态文件放在文档根目录并通过浏览器访问。").toStdString()
        << "</p>"
        "<p>"
        << QCoreApplication::translate("HttpServer",
            "默认首页由内置内容提供。如需自定义，请在文档根目录创建 <code>index.html</code>。").toStdString()
        << "</p>"
        "</body></html>";
    return ss.str();
}

// ===== StaticRequestHandlerFactory =====
HTTPRequestHandler* StaticRequestHandlerFactory::createRequestHandler(
    const HTTPServerRequest& request) {
    
    // 检查 WebSocket 升级请求
    if (request.has("Upgrade") && 
        Poco::icompare(request.get("Upgrade"), "websocket") == 0) {
        return new PageWebSocketHandler(_server);
    }
    
    return new StaticRequestHandler(_docRoot, _server);
}

// ===== NodeHttpServer =====
// 函数级注释：构造函数，初始化QObject基类与内部状态
NodeHttpServer::NodeHttpServer(QObject* parent) : QObject(parent) {}

NodeHttpServer::~NodeHttpServer()
{
    if (_running.load(std::memory_order_acquire)) {
        stop();
    } else {
        stopWsBroadcastThread();
    }
}

void NodeHttpServer::setDocRoot(const std::string& docRoot) {
    _docRoot = docRoot;
}

void NodeHttpServer::startWsBroadcastThread()
{
    if (_wsBroadcastThread) {
        return;
    }
    _wsBroadcastThread = new QThread();
    _wsBroadcastWorker = new QObject();
    _wsBroadcastWorker->moveToThread(_wsBroadcastThread);
    _wsBroadcastThread->start();
}

void NodeHttpServer::stopWsBroadcastThread()
{
    if (!_wsBroadcastThread) {
        return;
    }
    _wsBroadcastThread->quit();
    if (!_wsBroadcastThread->wait(2000)) {
        qWarning() << "WebSocket broadcast thread did not stop in time";
    }
    delete _wsBroadcastWorker;
    _wsBroadcastWorker = nullptr;
    delete _wsBroadcastThread;
    _wsBroadcastThread = nullptr;
    _wsBroadcastPending.store(0, std::memory_order_relaxed);
}

void NodeHttpServer::startDiscoveryResponder()
{
    if (_discoverySocket) {
        return;
    }
    _discoverySocket = new QUdpSocket(this);
    const bool bound = _discoverySocket->bind(
        QHostAddress::AnyIPv4,
        static_cast<quint16>(AppConfigs::FLOW_DISCOVERY_PORT),
        QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
    if (!bound) {
        qWarning() << "Failed to bind MergeLink discovery UDP port"
                   << AppConfigs::FLOW_DISCOVERY_PORT
                   << _discoverySocket->errorString();
        delete _discoverySocket;
        _discoverySocket = nullptr;
        return;
    }
    connect(_discoverySocket, &QUdpSocket::readyRead, this, &NodeHttpServer::onDiscoveryDatagram);
    qInfo() << "MergeLink discovery UDP listening on" << AppConfigs::FLOW_DISCOVERY_PORT;
}

void NodeHttpServer::stopDiscoveryResponder()
{
    if (!_discoverySocket) {
        return;
    }
    disconnect(_discoverySocket, &QUdpSocket::readyRead, this, &NodeHttpServer::onDiscoveryDatagram);
    _discoverySocket->close();
    _discoverySocket->deleteLater();
    _discoverySocket = nullptr;
}

QHostAddress NodeHttpServer::pickDiscoveryHost(const QHostAddress& peer) const
{
    const QHostAddress peerV4 = peer.toIPv4Address() ? QHostAddress(peer.toIPv4Address()) : peer;
    if (peerV4.isLoopback() || peerV4 == QHostAddress::LocalHost) {
        return QHostAddress(QHostAddress::LocalHost);
    }

    QHostAddress fallback;
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface& iface : interfaces) {
        if (!(iface.flags() & QNetworkInterface::IsUp)
            || !(iface.flags() & QNetworkInterface::IsRunning)
            || (iface.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            const QHostAddress ip = entry.ip();
            if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback()) {
                continue;
            }
            if (fallback.isNull()) {
                fallback = ip;
            }
            if (peerV4.isInSubnet(entry.ip(), entry.prefixLength())) {
                return ip;
            }
        }
    }
    return fallback.isNull() ? QHostAddress(QHostAddress::LocalHost) : fallback;
}

void NodeHttpServer::onDiscoveryDatagram()
{
    if (!_discoverySocket || !_running.load(std::memory_order_acquire)) {
        return;
    }

    while (_discoverySocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(static_cast<int>(_discoverySocket->pendingDatagramSize()));
        QHostAddress sender;
        quint16 senderPort = 0;
        const qint64 read = _discoverySocket->readDatagram(datagram.data(), datagram.size(), &sender, &senderPort);
        if (read <= 0 || senderPort == 0) {
            continue;
        }

        bool isDiscover = false;
        const QJsonDocument reqDoc = QJsonDocument::fromJson(datagram);
        if (reqDoc.isObject()) {
            const QJsonObject obj = reqDoc.object();
            const QString type = obj.value(QStringLiteral("type")).toString();
            isDiscover = (type == QLatin1String("flow_discover"));
        } else {
            const QByteArray trimmed = datagram.trimmed();
            isDiscover = (trimmed == "FLOW_DISCOVER" || trimmed.startsWith("FLOW_DISCOVER"));
        }
        if (!isDiscover) {
            continue;
        }

        const QHostAddress host = pickDiscoveryHost(sender);
        const QString currentFlowPath = ConfigManager::instance().getCurrentFlowPath();
        const QString projectName = currentFlowPath.isEmpty()
            ? QString()
            : QFileInfo(currentFlowPath).completeBaseName();

        QJsonObject reply;
        reply.insert(QStringLiteral("type"), QStringLiteral("flow_discover_reply"));
        reply.insert(QStringLiteral("v"), 1);
        reply.insert(QStringLiteral("kind"), QStringLiteral("mergelink"));
        reply.insert(QStringLiteral("name"), AppConstants::PRODUCT_NAME);
        reply.insert(QStringLiteral("version"), QStringLiteral(PRODUCT_VERSION));
        reply.insert(QStringLiteral("host"), host.toString());
        reply.insert(QStringLiteral("port"), _port);
        reply.insert(QStringLiteral("project"), projectName);

        const QByteArray payload = QJsonDocument(reply).toJson(QJsonDocument::Compact);
        _discoverySocket->writeDatagram(payload, sender, senderPort);
    }
}

void NodeHttpServer::enqueueWsBroadcast(const QByteArray& jsonUtf8)
{
    if (!_running.load(std::memory_order_acquire) || !_wsBroadcastWorker) {
        return;
    }
    // 断连风暴时避免无限堆积拖垮内存；丢掉旧流量优先保 UI
    constexpr int kMaxPending = 256;
    if (_wsBroadcastPending.load(std::memory_order_relaxed) >= kMaxPending) {
        return;
    }
    _wsBroadcastPending.fetch_add(1, std::memory_order_relaxed);
    const bool queued = QMetaObject::invokeMethod(
        _wsBroadcastWorker,
        [this, jsonUtf8]() {
            deliverWsBroadcast(jsonUtf8);
            _wsBroadcastPending.fetch_sub(1, std::memory_order_relaxed);
        },
        Qt::QueuedConnection);
    if (!queued) {
        _wsBroadcastPending.fetch_sub(1, std::memory_order_relaxed);
    }
}

void NodeHttpServer::deliverWsBroadcast(const QByteArray& jsonUtf8)
{
    if (!_running.load(std::memory_order_acquire)) {
        return;
    }
    const std::string jsonStr(jsonUtf8.constData(), static_cast<size_t>(jsonUtf8.size()));

    std::vector<std::shared_ptr<WsSession>> sessions;
    {
        QMutexLocker locker(&_wsMutex);
        sessions.assign(_wsHandlers.begin(), _wsHandlers.end());
    }

    std::vector<std::shared_ptr<WsSession>> dead;
    for (const auto& session : sessions) {
        if (!session || !session->alive()) {
            if (session) {
                dead.push_back(session);
            }
            continue;
        }
        if (!session->send(jsonStr)) {
            dead.push_back(session);
        }
    }

    for (const auto& session : dead) {
        session->forceClose();
        unregisterWebSocket(session);
    }
}

bool NodeHttpServer::start(int port) {
    if (_running.load(std::memory_order_acquire)) return true;
    // 函数级注释：启动HTTP服务器
    try {
        _port = port;
        // 若未设置文档根，默认使用当前工作目录下的 www 目录
        if (_docRoot.empty()) {
            Poco::Path cwd = Poco::Path::current();
            cwd.makeDirectory();
            cwd.append("www");
            _docRoot = cwd.toString();
        }
        ServerSocket svs(static_cast<Poco::UInt16>(_port));
        auto params = new HTTPServerParams();
        params->setMaxQueued(64);
        params->setMaxThreads(16);
        // 勿设为 Timespan(0,0)：会导致 poll 立即超时，WebSocket 握手失败
        // WebSocket 读写超时见 configureWebSocketTimeouts()
        params->setTimeout(Poco::Timespan(3600, 0));
        params->setKeepAliveTimeout(Poco::Timespan(3600, 0));
        
        _server = std::make_unique<HTTPServer>(new StaticRequestHandlerFactory(_docRoot, *this), svs, params);
        _server->start();
        startWsBroadcastThread();
        startDiscoveryResponder();
        _running.store(true, std::memory_order_release);
        emit serverStarted(_port);
        
        // 连接 OSCSender 信号（槽在主线程只做入队，真正的 sendFrame 在广播线程）
        connect(StatusContainer::instance(), &StatusContainer::statusUpdated, this, &NodeHttpServer::onOscMessageSent, Qt::UniqueConnection);

        LogRingBuffer::instance().setBroadcastCallback([this](const QJsonObject& payload) {
            broadcastJson(payload);
        });
        
        return true;
    } catch (const Poco::Exception& e) {
        stopWsBroadcastThread();
        _server.reset();
        _running.store(false, std::memory_order_release);
        qWarning() << "Failed to start HTTP server:" << e.displayText().c_str();
        return false;
    }
}

void NodeHttpServer::stop() {
    if (!_running.load(std::memory_order_acquire)) return;
    _running.store(false, std::memory_order_release);

    stopDiscoveryResponder();

    // 先切断日志广播，避免退出期再入队
    LogRingBuffer::instance().setBroadcastCallback({});
    disconnect(StatusContainer::instance(), &StatusContainer::statusUpdated, this, &NodeHttpServer::onOscMessageSent);

    // 先停广播线程，确保不会再对半开连接 sendFrame
    stopWsBroadcastThread();

    // 先拷贝再关连接：forceClose 唤醒 Poco receiveFrame，便于 HTTPServer::stop 收尾
    std::vector<std::shared_ptr<WsSession>> sessions;
    {
        QMutexLocker locker(&_wsMutex);
        sessions.assign(_wsHandlers.begin(), _wsHandlers.end());
        _wsHandlers.clear();
    }
    for (const auto& session : sessions) {
        if (session) {
            session->forceClose();
        }
    }

    if (_server) {
        // abortCurrent=true：关闭活跃连接底层套接字，避免 stop 等待长连接收尾
        try {
            _server->stopAll(true);
        } catch (...) {
        }
        try {
            _server->stop();
        } catch (...) {
        }
        _server.reset();
    }
    emit serverStopped();

    // 清空内存中的布局，避免新项目继承旧布局
    _layout = QJsonObject();
    _actionRegistry.clear();
}

void NodeHttpServer::registerWebSocket(const std::shared_ptr<WsSession>& session) {
    if (!session) {
        return;
    }
    QMutexLocker locker(&_wsMutex);
    _wsHandlers.insert(session);
}

void NodeHttpServer::unregisterWebSocket(const std::shared_ptr<WsSession>& session) {
    if (!session) {
        return;
    }
    QMutexLocker locker(&_wsMutex);
    _wsHandlers.erase(session);
}

void NodeHttpServer::onOscMessageSent(const StatusItem& message) {
    if (!_running.load(std::memory_order_acquire)) {
        return;
    }
    const QByteArray bytes = QJsonDocument(message.toJsonObject()).toJson(QJsonDocument::Compact);
    enqueueWsBroadcast(bytes);
}

QJsonObject NodeHttpServer::save() const
{
    QJsonObject obj = _layout;
    obj[QStringLiteral("actions")] = _actionRegistry.save();
    return obj;
}

void NodeHttpServer::load(const QJsonObject& layout)
{
    if (layout.contains(QStringLiteral("actions")) && layout.value(QStringLiteral("actions")).isArray()) {
        _actionRegistry.load(layout.value(QStringLiteral("actions")).toArray());
    }
    _layout = layout;
    _actionRegistry.syncUsedFromLayout(layout);
}

void NodeHttpServer::applyLayoutSave(const QJsonObject& layout)
{
    load(layout);
    notifyActionsChanged(QStringLiteral("sync"), QJsonObject());
}

QString NodeHttpServer::addAction(const QJsonObject& binding)
{
    const QString entity = _actionRegistry.addOrUpdate(binding);
    if (entity.isEmpty()) {
        return {};
    }
    const QJsonObject item = _actionRegistry.findByEntity(entity);
    notifyActionsChanged(QStringLiteral("add"), item);
    return entity;
}

bool NodeHttpServer::removeAction(const QString& entity)
{
    const QString key = _actionRegistry.resolveEntityKey(entity);
    const QJsonObject item = _actionRegistry.findByEntity(key);
    if (item.isEmpty()) {
        return false;
    }
    if (!_actionRegistry.remove(key)) {
        return false;
    }
    notifyActionsChanged(QStringLiteral("remove"), item);
    return true;
}

bool NodeHttpServer::patchAction(const QString& entity, const QJsonObject& patch)
{
    const QString key = _actionRegistry.resolveEntityKey(entity);
    if (!_actionRegistry.patch(key, patch)) {
        return false;
    }
    const QJsonObject item = _actionRegistry.findByEntity(key);
    notifyActionsChanged(QStringLiteral("patch"), item);
    return true;
}

void NodeHttpServer::broadcastJson(const QJsonObject& payload)
{
    if (!_running.load(std::memory_order_acquire)) {
        return;
    }
    enqueueWsBroadcast(QJsonDocument(payload).toJson(QJsonDocument::Compact));
}

void NodeHttpServer::notifyActionsChanged(const QString& action, const QJsonObject& item)
{
    QJsonObject evt;
    evt[QStringLiteral("event")] = QStringLiteral("actions_changed");
    evt[QStringLiteral("action")] = action;
    if (!item.isEmpty()) {
        evt[QStringLiteral("item")] = item;
    }
    evt[QStringLiteral("count")] = _actionRegistry.all().size();
    broadcastJson(evt);
}

// ======================================================================
// REST v1 路由委托（【2026-12-16】graph/tasks 实现已迁 RestApiService.cpp：
// 逻辑独立 + Settings 开关 + Runtime 不装配；本类仅保留装配点与转发）
// ======================================================================

void NodeHttpServer::setGraphApiModel(CustomDataFlowGraphModel* model)
{
    if (_restApi) {
        _restApi->setGraphApiModel(model);
    }
}

void NodeHttpServer::setTaskModel(ScheduledTaskModel* model)
{
    if (_restApi) {
        _restApi->setTaskModel(model);
    }
}

void NodeHttpServer::setRestApiService(std::unique_ptr<RestApiService> restApi)
{
    _restApi = std::move(restApi);
}

bool NodeHttpServer::handleRestApi(HTTPServerRequest& request,
                                   HTTPServerResponse& response,
                                   const std::string& path)
{
    if (!_restApi) {
        // Runtime（headless）：服务未装配，管理面恒不可用（页面服务不受影响）
        response.setStatus(HTTPResponse::HTTP_NOT_FOUND);
        response.setContentType("application/json; charset=utf-8");
        response.set("Cache-Control", "no-cache");
        std::ostream& ostr = response.send();
        ostr << "{\"ok\":false,\"error\":\"rest_api_disabled\"}";
        return true;
    }
    return _restApi->handleRequest(request, response, path);
}

