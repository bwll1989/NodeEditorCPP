# External Control HTTP / WebSocket 协议

## 概述

| 项 | 说明 |
|---|---|
| 默认端口 | `8992`（`AppConstants::HTTP_SERVER_PORT`） |
| 协议 | HTTP + WebSocket（同一端口） |
| 静态根目录 | 未设置时默认为进程当前目录下的 `www` |
| 缓存策略 | API / 动态响应：`Cache-Control: no-cache` |

用途：

- **WebSocket**：状态实时推送；客户端可下发控制指令或按地址查询
- **HTTP**：静态页面、控制 API、布局存取、媒体 / Flow 上传下载、设置页鉴权

---

## WebSocket

- 地址：`ws://<host>:8992/`（任意路径均可升级；推荐 `/ws`）
- 升级条件：请求头 `Upgrade: websocket`
- 服务端关闭默认收发超时（长连接）；支持 `PING` → `PONG`
- 状态变更时，服务端向**所有**已连接客户端广播

### 服务端推送（状态反馈）

由 `StatusItem::toJsonObject()` 生成：

```json
{"address":"/dataflow/DataFlow/3/int","value":60}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `address` | string | 状态地址 |
| `value` | bool / number / string / null | 当前值 |

### 客户端 → 服务端：控制指令

```json
{"address":"/dataflow/DataFlow/3/int","value":60}
```

- 地址字段兼容：`address` 或 `addr`（优先 `address`，WebSocket 路径下 `addr` 为备选）
- `value`：bool / number / string / null
- 处理：构建 `OSCMessage`，经 `StatusContainer::parseOSC` 异步执行

### 客户端 → 服务端：按需查询

```json
{
  "query": [
    "/dataflow/DataFlow/0/bool",
    "/dataflow/DataFlow/1/float"
  ]
}
```

- 仅对容器中**已存在**的地址回包
- 每个地址单独一条消息（格式同状态反馈）
- 同一帧 JSON 可同时包含 `query` 与控制字段（先处理 query，再处理控制）

### 前端示例

```js
const ws = new WebSocket('ws://' + location.host + '/ws');
ws.onopen = () => {
  ws.send(JSON.stringify({
    query: ['/dataflow/DataFlow/0/bool', '/dataflow/x']
  }));
};
ws.onmessage = (ev) => {
  const msg = JSON.parse(ev.data); // { address, value }
};
```

---

## HTTP API

所有 JSON API 响应均为 `Content-Type: application/json; charset=utf-8`。

### 路由一览

| 方法 | 路径 | 说明 |
|---|---|---|
| `POST` | `/api/auth/setting` | 设置页访问密码校验 |
| `POST` | `/api/command` | 发送控制指令（等同 WebSocket 控制） |
| `GET` | `/api/exec?...` | 联调回显（路径 + query） |
| `POST` | `/api/layout/save` | 保存布局到服务端内存 |
| `GET` | `/api/layout/load` | 加载服务端内存中的布局 |
| `POST` | `/api/upload/media?filename=` | 上传媒体文件 |
| `POST` | `/api/upload/flow?filename=` | 上传 `.flow` 并触发加载 |
| `GET` | `/api/download/current_flow` | 下载当前 Flow |
| `GET` | `/api/info/current_flow` | 查询当前 Flow 信息 |
| `GET` | `/api/info/app` | 查询软件名称与版本 |
| `*` | 其它路径 | 静态文件服务 |

---

### `POST /api/auth/setting`

校验 Web 设置页访问密码。

请求体：

```json
{"password":"..."}
```

| 结果 | HTTP | 响应 |
|---|---|---|
| 密码为空或匹配 | 200 | `{"ok":true}` |
| 密码错误 | 200 | `{"ok":false,"error":"unauthorized"}` |
| JSON 无效 | 400 | `{"ok":false,"error":"invalid_json"}` |
| 非 POST | 405 | `{"ok":false,"error":"method_not_allowed"}` |

说明：密码错误故意返回 200，避免浏览器控制台刷 401。期望密码来自 `ConfigManager::getWebAccessPassword()`。

---

### `POST /api/command`

发送控制指令，语义与 WebSocket 控制一致。

请求体：

```json
{"address":"/dataflow/DataFlow/3/int","value":60}
```

- 地址字段：`addr` 优先，否则取 `address`
- `value`：bool / number / string / null；其它类型拒绝

| 结果 | HTTP | 响应 |
|---|---|---|
| 成功 | 200 | `{"ok":true}` |
| JSON 无效 | 400 | `{"ok":false,"error":"invalid_json"}` |
| 缺少地址 | 400 | `{"ok":false,"error":"missing_addr"}` |
| value 类型不支持 | 400 | `{"ok":false,"error":"unsupported_value_type"}` |

---

### `GET /api/exec?...`

联调用：回显请求路径与查询串。前缀匹配 `/api/exec`。

```json
{"ok":true,"path":"/api/exec","query":"foo=bar"}
```

---

### `POST /api/layout/save`

将布局 JSON 保存到服务端**内存**（不写磁盘）。请求体需为 JSON Object；解析成功则覆盖内存布局。

```json
{"ok":true}
```

推荐布局格式（多页）：

```json
{
  "tabs": [
    {"id":"page_a","name":"页面A"},
    {"id":"page_b","name":"页面B"}
  ],
  "pages": {
    "page_a": {
      "items": [
        {"type":"Trigger 按钮","props":{"commandId":"/cmd/a"},"x":0,"y":0,"w":4,"h":2}
      ]
    },
    "page_b": {
      "items": [
        {"type":"滑块","props":{"commandId":"/cmd/b"},"x":1,"y":1,"w":6,"h":3}
      ]
    }
  },
  "activeTabId": "page_a"
}
```

兼容旧单页格式：`{ "items": [ ... ] }`。

服务端停止时会清空内存布局，避免新项目继承旧布局。

---

### `GET /api/layout/load`

返回内存中的布局 JSON（与上次 save / 内部 `load` 一致）。

- 内存非空：直接返回该 Object（不一定带 `ok` 字段）
- 内存为空：`{"ok":true,"items":[]}`

---

### `POST /api/upload/media?filename=<name>`

上传媒体二进制流。

| 项 | 说明 |
|---|---|
| Content-Type | `application/octet-stream`（约定） |
| 请求体 | 文件二进制 |
| 保存目录 | `AppConstants::MEDIA_LIBRARY_STORAGE_DIR` |
| 文件名 | query `filename`；会做路径/非法字符过滤 |

成功：

```json
{"ok":true,"path":"D:\\...\\yourfile.ext"}
```

| 错误 | HTTP | `error` |
|---|---|---|
| 非 POST | 405 | `method_not_allowed` |
| 文件名无效 | 400 | `missing_or_invalid_filename` |

---

### `POST /api/upload/flow?filename=<name>.flow`

上传项目文件；扩展名必须为 `.flow`（大小写不敏感）。

| 项 | 说明 |
|---|---|
| Content-Type | `application/octet-stream`（约定） |
| 保存目录 | `AppConstants::MEDIA_LIBRARY_FLOW_DIR` |
| 成功后 | 发射 `flowFileUploaded(path)`，由主窗口加载该项目 |

成功：

```json
{"ok":true,"path":"D:\\...\\project.flow"}
```

| 错误 | HTTP | `error` |
|---|---|---|
| 非 POST | 405 | `method_not_allowed` |
| 文件名无效 | 400 | `missing_or_invalid_filename` |
| 扩展名非 flow | 400 | `invalid_extension` |

---

### `GET /api/download/current_flow`

下载当前正在运行的 `.flow`（来自 `ConfigManager::getCurrentFlowPath()`）。

成功：

- `Content-Type: application/octet-stream`
- `Content-Disposition: attachment; filename="xxx.flow"`
- 响应体为文件二进制

| 错误 | HTTP | `error` |
|---|---|---|
| 非 GET | 405 | `method_not_allowed` |
| 无当前文件 | 404 | `no_file_running` |
| 磁盘上不存在 | 404 | `file_not_found` |

---

### `GET /api/info/current_flow`

查询当前 Flow 元信息。

成功：

```json
{"ok":true,"filename":"project.flow","path":"D:\\...\\project.flow"}
```

| 结果 | HTTP | 响应 |
|---|---|---|
| 无当前路径 | 200 | `{"ok":false,"error":"no_recent_file"}` |
| 文件不存在 | 200 | `{"ok":false,"error":"file_not_found"}` |
| 非 GET | 405 | `{"ok":false,"error":"no_file_running"}` |

---

### `GET /api/info/app`

查询软件名称与版本（与桌面端「关于」同源，`PRODUCT_VERSION`）。

成功：

```json
{"ok":true,"name":"Flow","version":"1.6.14"}
```

| 结果 | HTTP | 响应 |
|---|---|---|
| 非 GET | 405 | `{"ok":false,"error":"method_not_allowed"}` |

---

## REST v1 节点图 API（`/api/v1/graph`）

> 供 MCP（mergelink-mcp）与外部工具**增量编辑**当前数据流图；
> 与整文件上传 `/api/upload/flow` 互补：节点 ID 稳定、界面实时刷新、失败只影响单项操作。
> 仅作用于**导航栈当前层**（进入 Container 子图后操作的是子图）。

所有端点返回 JSON；成功 `{"ok":true,...}`，失败按语义返回 400/404/405，`{"ok":false,"error":"..."}`。

| 方法 | 路径 | 说明 |
|---|---|---|
| `GET` | `/api/v1/graph` | 读当前图（节点轻量信息 + 全部连线） |
| `POST` | `/api/v1/graph/nodes` | 创建节点，返回 `node_id` |
| `GET` | `/api/v1/graph/nodes/{id}` | 读单节点完整状态（含 internal-data） |
| `PATCH` | `/api/v1/graph/nodes/{id}` | 增量改属性/位置（internal-data 顶层键合并） |
| `DELETE` | `/api/v1/graph/nodes/{id}` | 删除节点（连线自动断开） |
| `POST` | `/api/v1/graph/connections` | 建连线 |
| `DELETE` | `/api/v1/graph/connections/{out}/{outPort}/{in}/{inPort}` | 删连线 |

### `POST /api/v1/graph/nodes`

```json
{"type": "String Source", "position": {"x": 120, "y": 80}}
```

- `type`：节点库注册名（与「插件管理/节点库」面板中的名称一致，如 `String Source`、
  `Image Display`、`Audio In`；非法类型返回 `unknown_node_type`）。
  类型名必须精确匹配注册名，通用名（如 `Add`）并非本工程注册类型。
- `position` 可省略（默认按现有节点数瀑布排布）

成功返回 `{"ok":true,"node_id":42,"node":{...saveNode 完整状态...}}`（`node_id` 为数字）。

### `POST /api/v1/graph/connections`

```json
{"out_node": 1, "out_port": 0, "in_node": 2, "in_port": 0}
```

| 结果 | HTTP | 说明 |
|---|---|---|
| 成功 | 200 | `{"ok":true,"connection":{...}}` |
| 端口越界 | 400 | `{"ok":false,"error":"port_out_of_range","out_ports":N,"in_ports":M}` |
| 类型不符/被占用 | 400 | `{"ok":false,"error":"connection_rejected","detail":"..."}` |
| 已存在 | 200 | `{"ok":true,"already_connected":true,...}` |
| 节点不存在 | 404 | `node_not_found` |

### `PATCH /api/v1/graph/nodes/{id}`

请求体（任意子集）：

```json
{
  "internal-data": {"value": 60},
  "position": {"x": 100, "y": 80},
  "remarks": "备注",
  "muted": false
}
```

- `internal-data` 为**顶层键合并**：只写要改的属性键，未携带的键保持不变
- 其余字段直写；返回更新后的节点完整状态

### 使能开关

REST v1 为**管理面**（可增删节点、上传工程并触发重启加载），默认**关闭**：

- **GUI（MergeLink）**：设置 → WEB 设置 → `REST API (MCP/外部工具)` 复选框
  （配置键 `Network/RestApiEnabled`，默认关）。切换**即时生效**（路由层逐请求
  读配置，无需重启端口）。
- **Runtime（MergeLink Runtime）**：不装配 REST 服务，`/api/v1/*` 恒返回
  `404 {"ok":false,"error":"rest_api_disabled"}`（不受开关影响）；页面服务
  （flow 上传打开 / 媒体上传 / WS 状态广播 / UDP 发现）照常可用。
- 未使能时所有 `/api/v1/*` 请求返回 `404 {"ok":false,"error":"rest_api_disabled"}`。

### 线程模型

HTTP 工作线程解析请求后经 `RestApiService::executeGraphOp` 派发到**主线程**执行
（`BlockingQueuedConnection`），模型访问与 GUI 串行，无需加锁。
图模型注册点：`DataflowViewsManger::updateGraphApiTarget()`（导航切换/重建时自动刷新）。

## REST v1 计划任务（`/api/v1/tasks`）

> 与节点图 API 同期新增。直接读写 `ScheduledTaskModel`（由 ScheduledTaskWidget 持有），
> 调度器每秒轮询模型，**增删改即时生效**，无需重启。
> 任务执行暂无事件推送（可后续经 WebSocket 广播 `taskExecuted`）。
> headless（MergeLink Runtime）不装配任务模型，该 API 返回 `rest_api_disabled`。
> 同受「使能开关」控制（见节点图 API 章节的使能开关小节）。

任务 JSON 结构（与工程内存储一致）：

```json
{
  "osc message": {"address": "/dataflow/DataFlow/3/int", "host": "127.0.0.1", "port": 6001, "type": "String", "value": "60"},
  "scheduled": {"type": "once", "time": "2026/12/16 20:00:00", "Conditions": ["Monday"]},
  "remarks": "开场亮灯"
}
```

- `scheduled.type`：`once`（一次性，`time` 为完整日期时间）或 `loop`（按星期循环，
  `Conditions` 为星期名数组）。模型统一以完整日期时间存储 `time`（GUI 内部=绑定日期+触发时刻）；
  REST 层接受纯时刻写法 `HH:mm:ss`（loop 常用），自动补当天日期后入模。

### 请求写法（POST / PATCH 均支持）

```json
{"address": "/dataflow/DataFlow/3/int", "host": "127.0.0.1", "port": 6001, "osc_type": "String",
 "value": "60", "schedule_type": "once", "time": "2026/12/16 20:00:00", "conditions": ["Monday"], "remarks": "开场亮灯"}
```

- **POST**：扁平字段自动收拢为完整结构（`osc_type`/`type` 均映射为 OSC 消息类型）；
  `host` 缺省 `127.0.0.1`、`port` 缺省 `6001`。
- **PATCH**：任意子集部分更新。扁平 OSC 字段（address/host/port/osc_type/type/value）
  与现有任务的 `osc message` **合并**（仅覆盖携带字段）；`schedule_type`/`time`/`conditions`
  收拢为 `scheduled` 部分更新（未携带的 `Conditions` 保持不变）；`remarks` 直写。
  完整结构键（`osc message`/`scheduled`/`remarks`）也照常支持。

| 方法 | 路径 | 说明 |
|---|---|---|
| `GET` | `/api/v1/tasks` | 列出全部任务（含 count） |
| `POST` | `/api/v1/tasks` | 新建任务，返回 `index` |
| `PATCH` | `/api/v1/tasks/{index}` | 部分更新（仅覆盖携带字段） |
| `DELETE` | `/api/v1/tasks/{index}` | 删除任务 |
| `PUT` | `/api/v1/tasks` | 整表替换（body = `{"tasks":[...]}`，同 `fromJson`） |

错误：`task_not_found`(404) / `invalid_task`（address 为空）(400) / `tasks_unavailable`(400)。

### 错误码汇总（REST v1）

所有 `/api/v1/*` 失败响应统一为 `{"ok":false,"error":"<错误名>"[,附加上下文字段]}`。

| 错误名 | HTTP | 出处 | 说明 |
|---|---|---|---|
| `rest_api_disabled` | 404 | 全部 `/api/v1/*` | 开关关闭或 Runtime 未装配 |
| `invalid_json` | 400 | 请求体解析失败 | POST/PATCH/PUT 必须为 JSON Object |
| `read_body_failed` | 400 | 请求体读取异常 | |
| `method_not_allowed` | 405 | 全部端点 | 方法不支持 |
| `unknown_resource` | 404 | graph / tasks | 子路径不匹配任何端点 |
| `graph_unavailable` | 200* | graph 全部 | 未注册图模型（未打开工程/栈空） |
| `tasks_unavailable` | 200* | tasks 全部 | 未装配任务模型 |
| `unknown_node_type` | 400 | POST nodes | 类型名不匹配注册名 |
| `invalid_node_id` | 400 | nodes/{id} | ID 非法 |
| `node_not_found` | 404 | graph nodes/connections | 节点不存在 |
| `nothing_to_patch` | 400 | PATCH nodes / PATCH tasks | 请求体无可识别字段 |
| `patch_rejected` | 400 | PATCH nodes | 模型拒绝补丁（applySnapshotNodes 失败） |
| `port_out_of_range` | 400 | POST connections | 附 `out_ports`/`in_ports` |
| `connection_rejected` | 400 | POST connections | 端口类型不符或被占用 |
| `connection_not_found` | 404 | DELETE connections | 连线不存在 |
| `invalid_connection_id` | 400 | DELETE connections | 四元组 ID 非法 |
| `missing_or_invalid_type` | 400 | POST nodes | 缺 `type` |
| `missing_or_invalid_connection_fields` | 400 | POST connections | 四元组缺漏/非法 |
| `invalid_task_index` | 400 | tasks/{index} | 下标非法 |
| `task_not_found` | 404 | PATCH/DELETE tasks | 下标越界 |
| `invalid_task` | 400 | POST tasks | `osc message.address` 为空 |
| `update_rejected` | 400 | PATCH tasks | 模型拒绝更新 |
| `graph_op_exception` / `task_op_exception` | 400 | 全部 | 主线程 op 抛异常（detail=what） |

> \* `graph_unavailable`/`tasks_unavailable` 为模型未注册的语义错误，随 op 结果返回（HTTP 400）。

### REST v1 小结

| 命名空间 | 状态 |
|---|---|
| `/api/v1/graph/*` | 节点图增量编辑（本文件上文） |
| `/api/v1/tasks/*` | 计划任务增删改查 |
| `/api/v1/timeline/*`、`/api/v1/preview/*` | 规划中（时间轴/预览画布） |

## 静态文件服务

- 文档根：`setDocRoot` 设置；默认 `./www`
- `/` 或空路径：优先 `www/index.html`，否则返回内置首页
- 安全：禁止 `..`、绝对路径；解析后必须仍在 docRoot 前缀下
- Content-Type：按扩展名推断（`html/htm/css/js/json/png/jpg/jpeg/gif/svg`），其它为 `application/octet-stream`
- 缓存：
  - `html` / `htm`、`service-worker.js`：`no-cache`
  - 其它静态资源：`public, max-age=31536000, immutable`
  - 支持 `ETag` + `If-None-Match` → `304 Not Modified`
- `service-worker.js` 额外头：`Service-Worker-Allowed: /`

---

## 行为说明

- WebSocket 控制与 `POST /api/command` 均走 `StatusContainer::parseOSC`
- 任意状态更新（`StatusContainer::statusUpdated`）都会经 WebSocket 广播
- 前端重连后建议只 `query` 当前界面绑定的地址，避免全量同步
- HTTP JSON API 统一 `Cache-Control: no-cache`

---

## 实现位置

| 模块 | 文件 |
|---|---|
| 声明 | `HttpServer.hpp` |
| 实现 | `HttpServer.cpp` |
| REST v1（graph/tasks） | `RestApiService.hpp/.cpp` |
| WebSocket | `PageWebSocketHandler` |
| HTTP 路由 | `StaticRequestHandler::handleRequest` |
| 广播 | `NodeHttpServer::onOscMessageSent` |
| 默认端口 | `ConstantDefines.h` → `HTTP_SERVER_PORT` |
