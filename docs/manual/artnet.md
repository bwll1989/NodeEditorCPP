---
title: "Art-Net / DMX / 时间码"
description: "灯光输出、DMX Universe 与演出时钟同步"
---

# Art-Net / DMX / 时间码

## 1. 全局 Art-Net 设置

**编辑 → 系统设置 → Artnet设置**：

| 设置项 | 默认 | 说明 |
|--------|------|------|
| 发送帧率 | 50 Hz | Art-Net 数据包的固定发送频率 |
| 合并模式 | 0 | 多来源数据合并策略（按工程需要选择） |

![Artnet 设置页](../assets/images/manual/settings-artnet.png)
<!-- TODO(截图): 设置对话框 Artnet 页 -->

## 2. DMX 链路怎么搭

典型灯光链路（节点从左到右连线）：

```
DMX Universe（512 通道数据）
   → [GDTF Fixture 解析灯具定义]（可选）
   → Artnet Out（发往灯光网关/灯具）
   或 DMX Device（直连设备）
```

- [DMX Universe](../nodes/DMXUniverse.md)：组织一路 512 通道 Universe；
- [Artnet Out](../nodes/ArtnetOut.md)：把 Universe 数据按 IP 发出（多 Universe、端口可增删）；
- [Universe Playback](../nodes/UniversePlayback.md)：回放 Universe 数据；
- [GDTF Fixture](../nodes/GDTFFixture.md)：解析标准 GDTF 灯具描述文件。

## 3. 时间码家族（演出时钟同步）

多机/多软件联动时用时间码统一"现在第几秒"：

| 节点对 | 时码类型 | 典型搭配 |
|--------|----------|----------|
| [LTC Generator](../nodes/LTCGenerator.md) / [LTC Decoder](../nodes/LTCDecoder.md) | 线性时间码（音频信号承载） | DAW 对时 |
| [MTC Generator](../nodes/MTCGenerator.md) / [MTC Decoder](../nodes/MTCDecoder.md) | MIDI 时间码 | DAW/设备 |
| [Artnet TC Generator](../nodes/ArtnetTimeCodeGenerator.md) / [Decoder](../nodes/ArtnetTimeCodeDecoder.md) | Art-Net 广播时码 | 灯光台、QLab、Resolume、其他 MergeLink |

统一用法：

1. 一方 **Generator** 发送时码；
2. 另一方 **Decoder** 接收；播放类节点（A/V Decoder、时间轴）接入其 SYNC 输出即跟随；
3. 断流自动定格，恢复后重新对齐（详见各解码器文档）。

## 4. Artnet 记录器（工具）

菜单 **工具 → Artnet 记录器** 打开独立工具 [ArtnetRecorder.exe]：

- 把现场传输的 Art-Net 数据**记录**下来，用于复现/分析灯光数据；
- 适合"先录一段灯光秀、再映射到视频"的创作流程。

![Artnet 记录器](../assets/images/manual/artnet-recorder.png)
<!-- TODO(截图): Artnet 记录器窗口 -->

## 5. 系统信息工具

菜单 **工具 → 系统信息** 打开 SysInfoViewer——查看本机 CPU/GPU/内存/网络等硬件信息，报障时一并发给技术支持。

---

**下一节 →** [输出到屏幕](display-output.md)
