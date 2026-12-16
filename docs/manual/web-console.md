---
title: "Web 远程控制台"
description: "网页卡片式控台（HTTP 8992 + WebSocket）"
---

# Web 远程控制台

MergeLink 内置一个**网页控制台**：手机/平板/电脑浏览器打开同一地址即可远程监控与控制工程，不需要装 App。

![Web 控制台](../assets/images/manual/web-console.png)
<!-- TODO(截图): 浏览器打开控制台主页 -->

## 1. 开启与访问

1. **编辑 → 系统设置 → WEB设置**：
   - **HTTP 服务器端口**：默认 `8992`；
   - **网页访问密码**：建议现场必设；
2. 菜单 **工具 → 打开网页控制台**（`Ctrl+Alt+H`）本机直接打开；
3. 其他设备访问 `http://<MergeLink主机IP>:8992`，输入密码进入。

## 2. 网页界面

仿 Home Assistant 的卡片体系：**View（视图/Tab）→ Section（分区）→ Card（卡片）**。

- 卡片类型：按钮/滑条/开关/数值显示等，绑定 OSC 地址后**双向实时**（值变化界面即时刷新）；
- 布局可在网页上编辑并保存，主程序可加载/切换布局。

![网页控台布局](../assets/images/manual/web-console-layout.png)
<!-- TODO(截图): 卡片布局界面 -->

## 3. WebSocket 协议（对接自研面板时看）

地址 `ws://<host>:8992/ws`：

| 方向 | 消息 | 说明 |
|------|------|------|
| 服务端 → 客户端 | `{"address":"/dataflow/DataFlow/3/int","value":60}` | 状态变化实时广播 |
| 客户端 → 服务端 | `{"address":"...","value":60}` | 控制指令（处理逻辑同 OSC） |
| 客户端 → 服务端 | `{"query":["/dataflow/..."]}` | 按需查询，按地址逐条回包 |

一帧 JSON 可同时含 `query` 与控制字段（先查询后控制）。

## 4. HTTP API

同一端口还提供控制 API、布局存取、媒体/Flow 上传下载、设置页鉴权等接口，完整清单见 `src/Widget/ExternalControl/protocol.md`。

## 5. MergeLinkViewer 桌面壳

`MergeLinkViewer.exe` 是内嵌网页控制台的桌面壳，适合触控一体机/操作工位：开机即控台，无需浏览器。

## 6. 安全建议

- 现场务必设置**网页访问密码**；
- 不要把 8992 暴露到公网；
- 跨网段访问确认防火墙放行 8992。

---

**下一节 →** [OSC / MQTT 控制](osc-mqtt.md)
