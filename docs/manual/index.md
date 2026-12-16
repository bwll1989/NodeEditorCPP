---
title: "MergeLink 用户手册"
description: "安装、上手、进阶到部署的完整使用手册"
---

# MergeLink 用户手册

欢迎使用 **MergeLink**——节点式可视化编程引擎，用于搭建多媒体演出、展厅、舞台演出的信号流与控制系统。

如果你用过 TouchDesigner、Disguise、Watchout 等软件，MergeLink 的使用直觉会很熟悉：**把功能节点放进画布，用连线把它们串成数据流**，再配合时间轴与媒体库，把创意变成一场演出。

## 三大核心概念

| 概念 | 是什么 | 典型例子 |
|------|--------|----------|
| **节点图** | 在画布上摆放节点并用连线组成数据流，是整个软件的"程序" | 视频文件 → 解码 → 画面输出 |
| **时间轴** | 安排片段在时间上何时播放，可驱动节点图 | 10:00 播放开场视频、12:00 淡入音乐 |
| **媒体库** | 统一管理视频/音频/图片/3D 模型等素材，节点从这里引用文件 | 导入一段 MP4，转码为 HAP5 后在 Video Decoder 中播放 |

## MergeLink 能做什么

- **视频**：播放、拼接、裁剪、抠像、投影融合（MPCDI/Vioso）、NDI/Spout 推流
- **音频**：多路解码、混音矩阵、闪避、噪声门、VST3/Faust 效果器
- **灯光与设备**：Art-Net/DMX 输出、串口/Modbus/CAN、TCP/UDP/OSC/MQTT 设备控制
- **AI 视觉**：人脸/手势/姿态识别、目标追踪（ONNX 加速）
- **远程控制**：网页卡片式控台（手机/平板可用）、OSC/MQTT 外部控制
- **AI 对话搭图**：通过 MCP 协议让 AI 助手直接搭改节点图（详见软件附带 `mcp/USER-GUIDE.md`）
- **时间线创作**：多轨时间轴、1D/2D/3D 曲线动画、时钟同步（LTC/MTC/Art-Net 时码）

## 手册导览

| 部分 | 章节 |
|------|------|
| **开始使用** | [安装与启动](getting-started.md) · [界面导览](interface-tour.md) · [5 分钟上手](quick-start.md) · [工程管理](project.md) |
| **核心面板** | [节点编辑器](node-editor.md) · [节点分类速查](node-categories.md) · [媒体库](media-library.md) · [时间轴](timeline.md) · [预览画布](preview-canvas.md) · [终端与计划任务](console-scheduler.md) |
| **外部控制** | [外部控制总览](external-control.md) · [Web 远程控制台](web-console.md) · [OSC / MQTT](osc-mqtt.md) · [Art-Net / DMX / 时间码](artnet.md) |
| **显示与部署** | [输出到屏幕](display-output.md) · [显示端与多机部署](display-deployment.md) |
| **系统与维护** | [系统设置](settings.md) · [插件管理器](plugins.md) · [授权](license.md) · [数据目录](data-directories.md) |
| **附录** | [快捷键速查](shortcuts.md) · [FAQ](faq.md) · [示例工程导览](examples.md) · [节点参考索引](../index.md) |

## 名词速查

| 术语 | 含义 |
|------|------|
| 数据流（DataFlow） | 一个 .flow 工程中由节点和连线组成的网络 |
| 端口（Port） | 节点左侧（输入）或右侧（输出）的连接点，颜色代表数据类型 |
| 属性 | 节点的可调参数（音量、路径、地址…），在右侧属性面板修改 |
| 同步源 | 提供时间基准的节点（时间轴、LTC/MTC/Art-Net 时间码），供播放类节点跟随 |
| Universe | 一组 512 通道的 DMX 数据 |
| 媒体库 | 集中存放素材的目录（`文档\MergeLink\`），节点用相对路径引用 |
| Advance 功能 | 需有效授权才能使用的进阶节点/功能 |

## 下一步

- 新手请从 **[安装与启动](getting-started.md)** 开始，然后跟着 **[5 分钟上手](quick-start.md)** 走一遍
- 想直接查某个节点？跳转 [节点参考索引](../index.md)（210+ 页节点文档；软件内画布创建菜单悬停节点也可直达）
