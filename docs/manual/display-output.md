---
title: "输出到屏幕"
description: "本机输出、采集推流与投影融合"
---

# 输出到屏幕

回答用户最常问的问题：**画面怎么上投影 / LED / 其他软件**。

## 1. 本机输出

| 节点                                          | 用途 |
|---------------------------------------------|------|
| [Window Display](../nodes/WindowDisplay.md) | 在指定窗口/显示器输出画面（可全屏） |
| [Image Display](../nodes/ImageDisplay.md)   | 通用图像输出 |
| [To Video File](../nodes/ToVideoFile.md)    | 录制为视频文件 |

用法：画面链路末端接输出节点 → 属性中选择目标窗口/屏幕 → 全屏播放。多屏排布在[预览画布](preview-canvas.md)取景，输出按画布布局出图。

## 2. 采集与推流

| 方向 | 节点 | 用途 |
|------|------|------|
| 输入 | [Camera](../nodes/Camera.md) / [Capture](../nodes/Capture.md) | 摄像头、屏幕/窗口采集 |
| 输入 | [RTSP In](../nodes/RTSPIn.md) / [NDI In](../nodes/NDIIn.md) / [Spout In](../nodes/SpoutIn.md) | 网络流、其他软件画面 |
| 输出 | [NDI Out](../nodes/NDIOut.md) / [Spout Out](../nodes/SpoutOut.md) / [To Video File](../nodes/ToVideoFile.md) | 推给 vMix/OBS/其他 MergeLink/录文件 |

## 3. 投影融合与异形

- [MPCDI](../nodes/MPCDI.md)：标准 MPCDI 融合网格（含缓存管理）；
- [Vioso](../nodes/Vioso.md)：Vioso 校准数据接入；
- 融合带羽化/黑位配合 [Image Over](../nodes/ImageOver.md) 等合成节点完成。

## 4. 输出没画面？检查清单

1. 链路末端**有没有接输出节点**——Image Display 只是预览；
2. Window Display 的目标窗口/屏幕选对（多显示器注意编号）；
3. 媒体是否转码完成（媒体库状态列）；
4. 预览帧率上限只影响监看，不是输出帧率（见[预览画布](preview-canvas.md#3-预览帧率上限)）；
5. 还不行 → [FAQ](faq.md) 与[显示端部署](display-deployment.md)。

---

**下一节 →** [显示端与多机部署](display-deployment.md)
