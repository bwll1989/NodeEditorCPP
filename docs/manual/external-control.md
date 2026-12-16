---
title: "外部控制总览"
description: "OSC 地址规范与四条外控通道"
---

# 外部控制总览

MergeLink 的工程搭好后，几乎每个属性都可以被外部程序控制。共四条通道：

| 通道 | 传输 | 默认端口 | 典型用途 |
|------|------|----------|----------|
| **OSC** | UDP | 控制 8991 / 反馈 8990 | 灯光台、手机控台、媒体服务器 |
| **MQTT** | TCP | 1883 | 物联网网关、中控、AI 工作流（Dify） |
| **HTTP + WebSocket** | TCP | 8992 | 网页控台、程序化集成、AI（MCP） |
| **Art-Net / LTC / MTC** | UDP/音频 | — | 灯光数据、演出时钟同步 |

端口与开关在 **编辑 → 系统设置** 对应页配置（见[系统设置](settings.md)），改动重启生效。

## 2. OSC 地址规范（全书最重要一节）

所有可控制属性都遵循统一地址：

```text
/dataflow/{节点别名}/{节点ID}/{属性}
```

| 段 | 含义 | 示例 |
|----|------|------|
| 别名 | 节点实例名（画布上可重命名，让地址语义化） | `MainVideo` |
| 节点ID | 节点数字编号（工程内唯一） | `3` |
| 属性 | 该节点可控制的属性（见节点文档「外部控制」表） | `play`、`gain` |

示例——让别名为 `Intro`、ID 为 3 的 Audio Decoder 播放：

```text
/dataflow/Intro/3/play   →   true
```

- 每个节点文档的「外部控制」表列出它支持的全部属性、类型与范围（例：[Audio Decoder 的 OSC 表](../nodes/AudioDecoder.md#4-外部控制osc-地址)）；
- 属性变化后，节点通过**反馈通道**（OSC 反馈端口 / WebSocket 广播）把最新值推回，地址相同、方向相反。

## 3. 状态反馈与按需查询

- **状态广播**：属性变化时向所有已连接 WebSocket 客户端推送：

  ```json
  {"address": "/dataflow/DataFlow/3/int", "value": 60}
  ```

- **按需查询**：向 WebSocket 发送：

  ```json
  {"query": ["/dataflow/DataFlow/0/bool", "/dataflow/DataFlow/1/float"]}
  ```

  服务端按地址逐条回包（仅回已存在的地址）；
- 一帧 JSON 可同时携带 `query` 与控制字段（先处理查询，再执行控制）。

完整协议（HTTP API、上传下载、鉴权）见工程文档 `src/Widget/ExternalControl/protocol.md`。

## 4. 导出动作（把属性变成网页按钮）

需要做成"按钮面板"时，不用手工抄地址——在画布上对准某个属性直接导出：

1. 在节点属性面板（或节点右键菜单）找到要暴露的属性，选择「**发送到网页控制台**」；
2. 弹出「**导出到网页控制台**」对话框：
   - **控制地址**：自动填入该属性的 OSC 地址（可修改）；
   - **显示名称**：卡片上显示的名字（默认按节点/属性生成，可改语义化名称）；
3. 点「确定」后动作进入控制台动作清单，网页控制台即可调用（后续在网页上把它做成按钮/滑块）。

动作清单保存在工程里（含名称、读写权限 read/write/readwrite、图标、是否已使用），换工程即换清单。

![导出到网页控制台](../assets/images/manual/export-action.png)
<!-- TODO(截图): 导出到网页控制台对话框 -->

## 5. REST API（`/api/v1/*`，进阶）

除了 WebSocket 实时控制，8992 端口还提供一套 REST 接口（REST v1），供 MCP 助手与外部程序**程序化查询和增量编辑**当前工程——节点 ID 稳定、界面实时刷新、单项失败不影响其他操作：

| 端点 | 说明 |
|------|------|
| `GET /api/v1/graph` | 读取当前图（节点 + 连线） |
| `POST /api/v1/graph/nodes` | 创建节点（`type` 用节点库注册名，如 `String Source`） |
| `GET` / `PATCH` / `DELETE /api/v1/graph/nodes/{id}` | 单节点 读 / 增量改 / 删除 |
| `POST /api/v1/graph/connections` | 建连线（端口与类型校验，失败返回原因） |
| `DELETE /api/v1/graph/connections/...` | 删连线 |
| `GET` / `POST` / `PUT /api/v1/tasks` | 计划任务 列表 / 新建（支持扁平写法） / 整表替换 |
| `PATCH` / `DELETE /api/v1/tasks/{index}` | 单任务 部分更新 / 删除 |

**开关与范围**：

- 默认**关闭**。在 **编辑 → 系统设置 → WEB 设置** 勾选「REST API (MCP/外部工具)」开启，**即时生效**，无需重启。
- **MergeLink Runtime（无头运行时）不开放 REST**：`/api/v1/*` 恒返回 `404 rest_api_disabled`（页面服务、WS 广播、UDP 发现照常可用）。
- REST 属管理面（可增删节点），仅建议受信任的本机/内网环境使用。
- 端点定义细节见工程文档 `src/Widget/ExternalControl/protocol.md`；MCP 用法见 `mcp/USER-GUIDE.md`。

## 6. 文件传输与远端取流

8992 端口同时承担素材分发通道：

| 接口 | 用途 |
|------|------|
| `POST /api/upload/media` | 上传媒体文件进媒体库（远程投递素材） |
| `POST /api/upload/flow` | 上传 .flow 并**自动加载**（已开工程时自动重启打开） |
| `GET /api/download/current_flow` | 下载当前运行中的工程 |
| `GET /api/info/app` / `api/info/current_flow` | 查软件版本 / 当前工程信息 |
| `POST` / `GET /api/layout/save` `load` | 网页控制台布局存取（内存，重启清空） |

显示端（MergePlayer）拉取素材走 **17002 素材 HTTP 服务**、局域网发现走 **17001 UDP 心跳**（见[显示端与多机部署](display-deployment.md)）。

## 通道怎么选？

| 场景 | 推荐通道 |
|------|----------|
| 手机/平板随手控 | [Web 控制台](web-console.md)（零开发卡片界面） |
| 灯光台/媒体服务器 | OSC 或 Art-Net |
| 物联网/中控系统 | MQTT |
| AI 助手搭图改参 | MCP（见软件附带 `mcp/USER-GUIDE.md`） |

---

**下一节 →** [Web 远程控制台](web-console.md)
