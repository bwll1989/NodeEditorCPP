---
title: "节点分类速查"
description: "10 大类节点地图与节点文档阅读指南"
---

# 节点分类速查

本页是 210+ 页节点参考的「地图」：先在这里找到大类，再进具体节点文档查参数。

## 10 大类一览

| 分类 | 干什么的 | 代表节点 |
|------|----------|----------|
| **Audio** | 音频解码/处理/路由/输出 | Audio Decoder（播音频）、Audio Matrix（混音路由）、Audio Device Out（进声卡） |
| **Connect** | 网络协议与外部通信 | TCP/UDP、OSC、MQTT、Serial Port、WebSocket |
| **Controls** | 逻辑与控制 | Condition、Switch、Math 全家、Curve 曲线族、Inject、JS Script |
| **Devices** | 硬件设备驱动 | PJLink（投影）、VLC Controller、ModBus、USR-IO 等 |
| **DMX** | 灯光控制 | DMX Universe、Artnet Out、GDTF Fixture |
| **Image** | 图像/视频处理与输出 | Video Decoder、Image Over、Window Display、NDI/Spout、MPCDI |
| **ONNX** | AI 视觉 | Face Detection、Object Detection、MediaPipe 姿态/手势 |
| **Other** | 其他 | Custom Script |
| **Property** | 参数源（面板旋钮） | Float/Int/String/Bool/Toggle/Vector Source |
| **Variable** | 变量存取（跨节点共享） | Variable In/Out、Float Variable、Trigger Source |

## 如何读节点参考文档

每页结构统一（例：[Audio Decoder](../nodes/AudioDecoder.md)）：

1. **节点说明**——用途与边界；
2. **端口说明**——输入/输出端口的类型、数量范围（连线依据）；
3. **界面与属性**——参数表（名称/类型/默认值/范围）；
4. **外部控制（OSC 地址）**——可被 `/dataflow/...` 控制的属性表；
5. 保存到工程的字段说明。

## Advance 授权节点

带 ⚠️ 标记的节点为 **Advance（进阶版）功能**，需有效授权才能加载（如 AJT 系列）。见 [授权与版本差异](license.md)。

## 别名说明

部分节点注册了**别名**（如 AJT Dimming Node 与 AJT Node 是同一调光模型），创建菜单与文档索引显示的名称可能不同，但指向同一节点页面。

---

**下一节 →** [媒体库](media-library.md)
