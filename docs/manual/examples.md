---
title: "示例工程导览"
description: "example 目录 20 组示例工程"
---

# 示例工程导览

软件 `example/` 目录附带 20 组示例工程，每个都是一个可打开的最小可用系统——**先找类似结构再改造，比从空白画布起步快得多**。

## 灯光与 Art-Net

| 工程 | 内容 | 涉及节点 |
|------|------|----------|
| **Artnet controls** | Art-Net 控制基础链路 | DMX Universe、Artnet Out |
| **Artnet to Reaper** | Art-Net 数据联动 Reaper（DAW） | Artnet Source、OSC |
| **ArtnetPlayback** | Art-Net 数据回放 | Universe Playback |

## 音频

| 工程 | 内容 |
|------|------|
| **Audio Play** | 最简音频播放（含 VST3 版 AudioPlayWithVST） |
| **Audio Analyzer** | 音频分析驱动现场控制（频段/节拍） |
| **AudioMatrix** | 多路音频混音矩阵 |

## 信号处理

| 工程 | 内容 |
|------|------|
| **Signal Condition** | 信号条件化（Range Map 等） |
| **Signal Count** | 计数场景 |
| **Signal hold** | 信号保持 |
| **calculator** | 用逻辑节点搭计算器 |
| **DataMappings** | 数据映射整理示范 |

## 网络与设备控制

| 工程 | 内容 |
|------|------|
| **NDI in and out** | NDI 收发链路 |
| **NDV Control** | NDV 播放器控制 |
| **PJLink** | 投影机 PJLink 控制 |
| **TSETL** | TSETL 设备控制 |
| **capture camera** | 摄像头采集 |
| **screenshot** | 截屏采集 |
| **MCPInterfaceTest** | MCP 接口联调工程 |

## 脚本与 AI

| 资源 | 内容 |
|------|------|
| **JSScripts/**（.js 脚本集） | calculator / counter / Fan 1CH / LedPar 3CH / Smoke 2CH / NumericalRemap / Template——配 [JS Script](../nodes/JSScript.md) 节点使用的脚本模板 |
| **DifyMqttControl**（dify_code_node_stdlib_mqtt.py） | Dify AI 工作流经 MQTT 控制节点参数的参考代码 |

## 打开方式

1. **文件 → 打开文件**（Ctrl+O）选择 example 目录下对应 `.flow`；
2. 先看整体结构，再逐个选中节点看属性；
3. 修改后 `Ctrl+Shift+S` **另存**到自己的目录，避免覆盖原示例。

!!! tip "示例是最好的老师"
    想实现某种效果，先在示例里找类似结构替换成自己的素材/设备，比从空白画布起步快得多。
