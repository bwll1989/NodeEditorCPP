---
title: "OSC / MQTT 控制"
description: "OSC 与 MQTT 通道的配置与对接"
---

# OSC / MQTT 控制

## 1. OSC 控制

OSC（Open Sound Control）是灯光台、媒体服务器、手机控台间通用的 UDP 控制协议。

### 1.1 配置（编辑 → 系统设置 → OSC设置，重启生效）

| 设置项 | 默认 | 说明 |
|--------|------|------|
| OSC 控制端口 | 8991 | 外部设备向此端口发控制指令 |
| OSC 反馈主机 | 255.255.255.255 | 节点状态变化时反馈消息发往的地址 |
| OSC 反馈端口 | 8990 | 反馈消息的目标端口 |
| OSC 内部主机 | 127.0.0.1 | 软件内部 OSC 环回地址 |
| 启用 | 关 | 是否启用 OSC 通道 |

![OSC 设置页](../assets/images/manual/settings-osc.png)
<!-- TODO(截图): 设置对话框 OSC 页 -->

### 1.2 用法

- 地址规范与示例见[外部控制总览](external-control.md#2-osc-地址规范)；
- 节点文档的「外部控制」表 = 该节点可用的 OSC 属性清单；
- 手机端用 TouchOSC 等标准 OSC 面板 App 直连控制端口即可；
- 时间轴播放控制有固定地址树 `/timeline/master/{play,pause,stop,currentFrame}`，外部设备可直接驱动播放（见[时间轴](timeline.md)）；
- 反馈是**双向同地址**：属性变化即时从反馈端口推回最新值，控制端可长驻监听做状态同步。

## 2. MQTT 控制

MQTT 适合接入物联网网关、中控系统或 AI 工作流（Dify）。

### 2.1 配置（编辑 → 系统设置 → MQTT设置，重启生效）

| 设置项 | 默认 | 说明 |
|--------|------|------|
| 启用 | 关 | 勾选后启用 MQTT 客户端 |
| Broker 地址 | 127.0.0.1 | **仅填主机名**，勿带 `mqtt://` 前缀（公共 Broker 如 `broker.emqx.io`） |
| 端口 | 1883 | Broker 端口 |
| 用户名 / 密码 | 空 | 公共 Broker 可留空；密码输入框掩码显示 |
| 控制 / 反馈主题 | `flow/control` / `flow/feedback` | 订阅与发布主题，可按现场规划修改 |

### 2.2 主题约定

| 主题 | 方向 | 载荷 |
|------|------|------|
| `flow/control` | 订阅（下行控制） | `{"address":"/dataflow/...","value":...}` |
| `flow/feedback` | 发布（状态上报） | 同上格式 |

控制消息处理逻辑与 WebSocket 一致（构建 OSCMessage 后按地址路由），**节点文档的 OSC 地址表对 MQTT 同样适用**。

### 2.3 与 Dify 等 AI 平台联动

示例 [DifyMqttControl](examples.md) 演示 Dify 工作流经 MQTT 控制节点参数的完整链路，可作接入模板。

---

**下一节 →** [Art-Net / DMX / 时间码](artnet.md)
