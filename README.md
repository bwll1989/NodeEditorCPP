# Merge-Link

**Merge-Link** 是一款面向演出、展陈与现场控制的**可视化节点编排软件**。它将**数据流编辑器**、**时间轴**与**外部协议控制**整合在同一套工程中，让你用「连线」的方式搭建灯光、音视频、设备通信与自动化逻辑，而无需编写大量底层代码。

同时提供无界面版本 **Merge-Link Runtime**，适合部署在控台、服务器或长期运行的现场环境。

---

## 适用场景

| 场景 | 典型用法 |
|------|----------|
| 灯光控制 | Art-Net / DMX 收发、Universe 录制与回放、与 Reaper 等 DAW 联动 |
| 音视频 | 摄像头 / NDI / Spout / RTSP 采集，解码播放，VST3 / FMOD，LTC 时间码；**ISF** 着色器特效、**Vioso** 投影 Warp+Blend |
| 设备通信 | 串口、TCP/UDP、WebSocket、HTTP、OSC、MQTT、Modbus TCP、CAN、PJLink、Q-SYS |
| 现场自动化 | 热键触发、条件分支、边沿检测、延迟队列、值查表、Snapshot 切场、脚本扩展 |
| AI 视觉 | YOLO 目标/姿态/人脸检测（ONNX）、MediaPipe 手势/姿态/分割、**零训练手势动作匹配**（GestureRecorder 录制 → Gesture 节点识别）、风格迁移 |
| 远程控制 | 内置 HTTP 网页控制台、全局 OSC 地址树、计划任务 |

---

## 程序组成

| 程序 | 用途 |
|------|------|
| **Merge-Link** | 完整 GUI：编辑、调试、预览、媒体管理 |
| **Merge-Link Runtime** | 无界面后台运行：加载同一套 `.flow` 工程，保留 HTTP 服务、系统托盘、插件加载与数据流执行 |

两者**互斥单实例**（不可同时运行）。

配套独立工具：**GestureRecorder**（手势动作库录制）、**ArtnetRecorder**（Art-Net 信号录制回放）、**media_display**（显示端，接收场景下发，多屏自含部署）。

---

## 核心架构

```mermaid
flowchart TB
    subgraph UI["Merge-Link 桌面端"]
        DF[数据流编辑器]
        TL[时间轴]
        ST[舞台 / 屏幕视图]
        ML[媒体库]
        EC[WebInterface 网页控制台]
        LG[日志与属性面板]
    end

    subgraph Runtime["运行内核"]
        NP[节点图执行]
        EV[GlobalEventBus 全局事件总线]
        BR[ModelDataBridge]
        GS[GraphSnapshotBridge]
        SC[StatusContainer]
    end

    subgraph External["外部接口"]
        OSC[OSC 控制 / 反馈]
        HTTP[HTTP / WebSocket]
        MQTT[MQTT 可选]
    end

    subgraph Plugins["插件体系"]
        Nodes[".node 节点插件 × 100+"]
        BuildIn[BuildInNodes 内置节点]
        Clips["时间轴 Clip 插件"]
        JS["CustomScript / QML Script"]
        VST["VST3 动态节点"]
    end

    DF --> NP
    TL --> NP
    ST --> TL
    NP --> EV
    EV --> OSC
    EV --> HTTP
    EV --> MQTT
    EV --> SC
    Plugins --> NP
    BR --> DF
    BR --> TL
    GS --> DF
    EC --> HTTP
```

**一条工程（`.flow`）通常包含：**

- 一个或多个**数据流**（DataFlow）：节点图、连线、参数
- **时间轴**（Timeline）：按时间编排的片段（Clip）
- **舞台**（Stage）：与时间轴关联的可视化布局
- **媒体库**、**计划任务**、**外部控制**配置

数据流之间可通过 **ModelDataBridge** 与时间轴互相驱动，实现「时间轴控节点、节点控时间轴」的双向联动。**GraphSnapshotBridge** 为 Snapshot 节点提供图级快照捕获与召回能力。

---

## 主要功能模块

### 1. 数据流编辑器

基于 [QtNodes](https://github.com/bwll1989/nodeeditor) 的可视化节点图：

- 拖拽节点、连接端口、分组、撤销/重做
- 多个数据流标签页，每个数据流独立运行
- 节点内嵌参数面板；部分节点支持动态端口数量
- **BuildInNodes** 静态库提供 Source / Variable / In / Out / Image Show / Window Display / Container 等基础节点
- **100+ 个官方节点插件目录**（见 `src/Nodes/CMakeLists.txt` 的 `ALL_NODES`，编译产出 108 个 `.node` 插件），连同 23 个内置节点模型与 6 类时间轴片段，共 **130+ 种节点模型**，按类别组织在节点库中

每个节点插件目录下均有面向用户的 **`Doc.md`**（节点说明、端口、界面、用法、示例）。

### 2. 媒体库

媒体库按扩展名自动分类，分组**默认折叠**（文件多时减少滚动）。分类包括：

| 分类 | 典型扩展名 |
|------|------------|
| Video / Audio / Image | `.mp4` `.wav` `.png` 等 |
| DMX | `.dmx` |
| 3D Models | `.obj` `.fbx` `.gltf` 等 |
| Documents | `.json` `.ini` `.txt` `.csv` 等 |
| **Vioso** | `.vwf`（投影校准） |
| **ISF** | `.fs`（Interactive Shader Format） |
| Child Flows | `.childflow` |
| **Gestures** | `.gesture`（手势动作库） |

导入对话框按上述分类提供筛选；可将文件拖入画布创建对应节点（如 Video Decoder、Vioso、ISF、Gesture、Container 等）。存储目录默认：`文档/Merge-Link/Medias`。

### 3. 时间轴

非线性时间编排（时间轴组件收编自 [QtTimeLine](https://github.com/bwll1989/QtTimeLine)，现为分层库：时间轴视图 `src/Common/TimeLineBase`、片段基类 `src/Common/BaseClass`、片段通用 UI `src/Common/ClipPanelBase`）：

- 多轨道、多片段、缩放与播放控制
- 支持 **LTC / MTC / 音频 / 视频** 等同步方式
- 与 TimeLineNode 及 GlobalEventBus 联动
- **时间轴音频总线**（TimeLineAudioBus）：片段音频汇聚输出与预览监听，工具栏内置实时电平表
- 可通过 WebSocket 远程控制 NodePlayer

**当前启用的 Clip 插件**（片段插件，见 `src/Clips/`，基类在 `src/Common/BaseClass`）：

| Clip | 说明 |
|------|------|
| VideoClip | 视频片段播放 |
| ImageClip | 图片序列 / 静态图 |
| TextClip | 文本片段 |
| AudioClip | 音频片段 |
| LiveClip | 实时源（NDI/Spout 等）片段 |
| ControlClip | 控制指令片段（播放头进入区间即逐条发送 OSC 指令） |

> 新增媒体类型 = 在 `src/Clips/` 新建一类插件目录（继承 `AbstractClipModel` / `SceneClipModel`）并在清单注册。

### 4. 外部控制与网页控制台

Merge-Link 通过 **GlobalEventBus** 将节点参数映射为统一的 OSC 风格地址树，便于外部系统读写。

**典型地址格式：**

```
/dataflow/{数据流别名}/{节点ID}/{参数路径}
/timeline/{...}
```

**默认端口**（可在系统设置中修改，定义见 `ConstantDefines.h`）：

| 通道 | 默认端口 | 说明 |
|------|----------|------|
| OSC 反馈 | 8990 | 向外推送状态 |
| OSC 控制 | 8991 | 接收外部控制 |
| HTTP / WebSocket | 8992 | 网页控制台 |

**控制方式：**

| 方式 | 说明 |
|------|------|
| OSC | 节点 Q_PROPERTY 与 ExternalBinding 自动暴露为地址 |
| HTTP / WebSocket | 菜单 **工具 → 打开网页控制台**（快捷键 `Ctrl+Alt+H`，默认 `http://127.0.0.1:8992`） |
| MQTT | 可选启用，主题 `flow/control` / `flow/feedback` |
| 计划任务 | 日历式定时触发，与时间轴 / 数据流配合 |
| MCP 桥接器 | Claude 等外部 AI 智能体经 MCP 读写工程参数、触发流程（示例见 `MCPInterfaceTest`） |

#### Merge-Link WebInterface

网页控制台前端位于 [`WebInterface/`](WebInterface/)，采用 **Lit 3 + TypeScript** 重构，布局与交互大量参考 [Home Assistant Lovelace Sections](https://demo.home-assistant.io/?demo=sections)：

| 能力 | 实现 |
|------|------|
| 布局 | **View → Section → Card** + CSS Grid（布局格式 v2） |
| 状态 | **FlowStore**（对标 `hass.states`） |
| 通信 | **WebSocket**（Merge-Link 现有 `/ws` 协议） |
| 卡片 | 注册表 + `createCardElement`（tile、slider、switch、chart 2D/3D、climate、media 等） |
| 扩展 | `registerCard` 注册第三方卡片 |

**从桌面端导出控件到网页：**

在数据流画布中，对节点参数右键选择发送到网页控制台，通过 **ExportActionDialog** 配置名称与实体地址，写入服务端 **ActionRegistry**，即可在 WebInterface 编辑器中拖拽使用。

**HTTP API 与协议细节**见 [`src/Widget/ExternalControl/protocol.md`](src/Widget/ExternalControl/protocol.md)（布局存取、媒体 / 工程上传下载、鉴权等）。

**开发与部署**详见 [`WebInterface/README.md`](WebInterface/README.md)；第三方卡片开发见 [`WebInterface/docs/third-party-cards.md`](WebInterface/docs/third-party-cards.md)。

静态资源部署目录（与 `Merge-Link.exe` 同目录）：

```
build/bin/www/
├── index.html
└── assets/
```

> 程序启动时会将工作目录设为 exe 所在目录，因此 `www/` 应放在 `build/bin/` 下。若缺少 `www/index.html`，HTTP 服务会回退到内置占位页。

### 5. Snapshot 与内部命令

**Internal Commands** 插件提供三种节点变体：

| 变体 | 类别 | 说明 |
|------|------|------|
| Internal Commands | Controls | 批量发送应用内 OSC 命令（StatusContainer） |
| Osc Out Group | Connect | 批量向外部发送 OSC |
| Snapshot | Controls | 捕获选中节点的 `save()` 状态，一键 `load()` 召回 |

Snapshot 典型流程：画布选中节点 →「捕获选中」→ 点击互斥预设按钮恢复参数。**按节点 ID 绑定**，不重建节点、不改变连线拓扑。工程 load 后会自动召回活动预设。

> 各节点需在 `save()/load()` 中完整持久化运行时状态（如播放中、设备连接参数等），Snapshot 才能正确切场。详见各节点 `Doc.md`。

### 6. 插件化扩展

| 类型 | 输出位置 | 说明 |
|------|----------|------|
| C++ 节点插件 | `bin/plugins/DataFlow/*.node` | 参考 `src/Nodes/<NodeName>/` |
| JS 自定义节点 | 运行时扫描 JS 目录 | CustomScriptNode |
| QML Script 节点 | 同上 | 支持 `setUiSchema` 声明式面板 |
| VST3 插件 | `<程序目录>/plugins/VST3/*.vst3` | 每个插件注册为独立节点 |
| 时间轴片段 | Clip 插件 | 参考 `src/Clips/` |
| WebInterface 卡片 | 前端注册表 | 参考 `WebInterface/src/panels/lovelace/cards/` |

菜单 **插件 → 插件管理器** 可加载 / 卸载节点；**插件 → 打开插件文件夹** 快速定位插件目录。

CMake 选项 **`BUILD_ALL_NODES`**（默认 ON）可一次编译全部节点插件。

---

## 节点库概览

官方节点按 **PLUGIN_TAG** 分为以下类别。完整插件列表见 [`src/Nodes/CMakeLists.txt`](src/Nodes/CMakeLists.txt) 中的 `ALL_NODES`；各节点详细说明见对应目录下的 `Doc.md`。

### Controls — 控制与逻辑

Delay、Switch、Merge、Condition、Edge Trigger、Count、Range Map、Hold、Inject、Distribute、Value Lookup、Keyboard In、Extract、LFO、Curve、Math / Logic 运算、TimeLineNode、Data Info、Data Visual、File Load（JSON / INI / Image）、To Files（图像 / 视频 / 音频 / 文本导出）、JavaScript、QML Script、CustomScript、Internal Commands、Snapshot、Container（子图）等。

### Connect — 网络与协议

Serial Port、TCP Server / Client、UDP Socket、WebSocket Server / Client、HTTP Client、OSC In / Out、Mqtt Client、PJLink、Ping（ICMP）、Sync Out / In（跨主机 Variable 同步）、CAN Bus 等。

### Image — 图像与视频

Camera、Capture、ROI、Scale / Crop / Threshold / Switch 等 Image Operates 算子集、NDI In / Out、Spout In / Out、RTSP、Color 系列、Video Decoder、Image Const / Text To Image / Image Layout、Rect、Size Var、**Vioso**（`.vwf` Warp+Blend，多投影通道动态输出口）、**ISF**（`.fs` 着色器，INPUTS 动态映射为端口，含 audio / audioFFT）、**Libretro**（复古游戏主机模拟，游戏画面作为图像源输出）等。

详见 [`src/Nodes/ViosoNode/Doc.md`](src/Nodes/ViosoNode/Doc.md)、[`src/Nodes/ISFNode/Doc.md`](src/Nodes/ISFNode/Doc.md)。

### Audio — 音频

Audio Device In / Out、Audio Decoder、Noise Generator、Audio Matrix、Ducking / CrossFader / Priority、LTC / MTC Decoder / Generator、Fmod、VST3（动态扫描）、Audio Analysis、WebMic（浏览器麦克风采集）、TimeLineAudioBus（时间轴音频总线）。

### DMX — 灯光

Artnet In / Out、DMX Device、DMX Universe、Universe Playback、GDTF（通用灯具描述格式）。

### Devices — 现场设备

Mpv Controller、VLC Remote、NDV Server / Player、PLC ModBus、Modbus Master / Slave、DAW Controller、TSETL、showStoreGBx、USR-IO808 / USR-IO424、Aurora S、SlideShow 数字标牌、ENTTEC S-Play、FT-C040A 触摸屏、Q-SYS QRC、AgileX Ranger Mini / Nav Controller / Mission、PosiStageNet（PSN 舞台定位跟踪）等。

### ONNX — AI 推理

Object Detection、Pose Detection、Face Detection、Style Transfer（YOLO v11n）、MediaPipe 手部 / 姿态 / 人体分割、**Gesture**（手势识别：加载 `.gesture` 动作库做零训练模板匹配，每个手势一个动态输出口；配套独立录制工具 **GestureRecorder**，见 [`tools/GestureRecorder/README.md`](tools/GestureRecorder/README.md)）。

详见 [`src/Nodes/GestureNode/Doc.md`](src/Nodes/GestureNode/Doc.md)。

### 未纳入默认构建的节点

以下目录存在源码，但不在 `ALL_NODES` 中或 CMake 已注释：**LuaScriptNode**、**PythonScriptNode**、**ImageCompareNode**、**HttpRestClientNode**。

---

## 快速开始

### 运行

1. 启动 **Merge-Link.exe**
2. **文件 → 打开文件**，选择 `.flow` 工程；或命令行：`"Merge-Link.exe" "path/to/project.flow"`
3. 从底部**节点库**拖拽节点到画布，连接端口
4. 需要远程控制时，打开 **工具 → 打开网页控制台**

### 工程与数据目录

| 类型 | 默认位置（Windows） |
|------|---------------------|
| 工程文件 `.flow` | 用户自选路径 |
| 媒体库 | `文档/Merge-Link/Medias` |
| 默认 Flow 目录 | `文档/Merge-Link/Flows` |
| 日志 | `文档/Merge-Link/Logs` |
| 配置 / 最近文件 | `文档/Merge-Link/Cfg` |
| 崩溃恢复 | `文档/Merge-Link/Recovery` |

### 示例工程

`example/` 目录提供可直接打开的流程示例：

| 目录 | 说明 |
|------|------|
| `Artnet controls` / `ArtnetPlayback` | Art-Net 控制与回放 |
| `Artnet to Reaper` | Art-Net 驱动 Reaper |
| `Audio Play` / `AudioMatrix` / `Audio Analyzer` | 音频播放、矩阵与分析 |
| `NDI in and out` | NDI 视频流 |
| `DataMappings` | 时间轴与数据流映射 |
| `Signal Condition` / `Signal Count` / `Signal hold` | 信号处理 |
| `PJLink` / `NDV Control` / `TSETL` | 设备控制 |
| `capture camera` | 摄像头采集 |
| `calculator` / `JSScripts` | JavaScript 脚本示例 |
| `MCPInterfaceTest` | MCP / 外部 AI 接口联调（含 Python 适配器） |
| `DifyMqttControl` | MQTT 与 Dify 集成示例 |

---

## 构建说明

### 环境要求

| 项目 | 要求 |
|------|------|
| 平台 | Windows 64 位 |
| 编译器 | Visual Studio 2019 / 2022（MSVC） |
| Qt | 6.5+（CMakeLists 默认 `C:/Qt/6.5.3/msvc2019_64`，需按本机修改） |
| CMake | 3.10+ |
| 语言标准 | C++17 |
| Node.js | 18+（仅构建 WebInterface 时需要） |

**第三方依赖** 见 [`res/README.md`](res/README.md)（开源声明、SDK 用途、`3rdParty/` 目录对照与运行时 DLL 说明）。预编译 / 源码依赖位于 `3rdParty/`。

与 GPU 特效相关的新增依赖：

| 目录 | 用途 | 运行时 |
|------|------|--------|
| `3rdParty/VIOSO_API` | Vioso 节点 Warp+Blend | 拷贝 `VIOSOWarpBlend64.dll` 到 `bin/` |
| `3rdParty/VVISF-GL` | ISF 节点（VVGL / VVISF / GLEW） | 需 `glew32.dll` |

### 编译 C++ 主程序

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

### 编译网页控制台（可选）

```bash
cd WebInterface
npm install
npm run build
```

将 `WebInterface/dist/` **内的全部文件**复制到 `build/bin/www/`（与 `Merge-Link.exe` 同级），详见 [`WebInterface/README.md`](WebInterface/README.md)。

### 输出目录

```
build/bin/Merge-Link.exe
build/bin/Merge-Link Runtime.exe
build/bin/GestureRecorder.exe    # 手势动作库录制工具（放在 bin 下运行，复用 plugins/Models）
build/bin/ArtnetRecorder.exe     # Art-Net 信号录制工具
build/bin/display/               # media_display 显示端（自含目录，配置见其中 config.ini）
build/bin/www/                  # WebInterface 静态资源（需手动或脚本部署）
build/bin/plugins/DataFlow/*.node
```

---

## 项目结构

```
NodeEditorCPP/
├── main.cpp                      # Merge-Link GUI 入口
├── headless_main.cpp             # Merge-Link Runtime 入口
├── CMakeLists.txt                # 主工程与依赖配置
├── WebInterface/                 # 网页控制台前端（Lit + TypeScript + Vite）
│   ├── src/                      # 卡片、布局编辑器、FlowStore
│   ├── docs/                     # 第三方卡片开发指南
│   └── dist/                     # npm run build 输出（部署到 bin/www）
├── src/
│   ├── Nodes/                    # C++ 节点插件（每目录编译为一个或多个 .node）
│   │   ├── CMakeLists.txt        # ALL_NODES 列表
│   │   ├── BuildInNodes/         # 内置节点静态库
│   │   └── <NodeName>/           # 插件源码 + Doc.md
│   ├── Clips/                    # 时间轴片段插件
│   ├── Common/
│   │   ├── AppConfig/            # 配置、常量、自动保存
│   │   ├── BaseClass/            # AbstractDelegateModel 等基类
│   │   ├── TimeLineBase/         # 时间轴视图库
│   │   ├── ClipPanelBase/        # 时间轴片段通用 UI
│   │   ├── MediaCore/            # 媒体核心（解码 / 音频 / 显示桥接）
│   │   ├── DataTypes/            # Image / Audio / Variable 等数据类型
│   │   ├── Devices/              # 设备驱动与桥接
│   │   │   ├── StatusContainer/  # 全局事件总线
│   │   │   ├── ModelDataBridge/  # 数据流 ↔ 时间轴桥接
│   │   │   ├── GraphSnapshotBridge/  # Snapshot 图级快照
│   │   │   ├── MediaLibrary/     # 媒体库
│   │   │   └── ...               # OSC / MQTT / Artnet / TCP 等
│   │   └── GUI/                  # 通用 UI 组件
│   └── Widget/                   # 主窗口与各功能面板
│       ├── MainWindow/           # 主窗口、无边框退出确认等
│       ├── NodeWidget/           # 数据流视图与 GraphModel
│       ├── TimeLineWidget/
│       ├── ExternalControl/      # HTTP 服务、ActionRegistry、protocol.md
│       ├── MediaLibraryWidget/   # 媒体库树（分类默认折叠）
│       └── ...
├── example/                      # 示例 .flow 工程
├── res/                          # 资源、样式、第三方说明（README.md）
└── 3rdParty/                     # 依赖（QtNodes、FFmpeg、OpenCV、VIOSO_API、VVISF-GL 等）
```

---

## 自定义开发

### 新增 C++ 节点

1. 复制 `src/Nodes/` 下任一节点目录
2. 实现 `*DataModel`（继承 `AbstractDelegateModel`）与 `PluginDefinition`
3. 将目录名加入 `src/Nodes/CMakeLists.txt` 的 `ALL_NODES`
4. 编译后 `.node` 输出至 `bin/plugins/DataFlow/`
5. 在目录内维护 `Doc.md`（建议五段结构：说明 / 端口 / 界面 / 用法 / 示例）

### 持久化与 Snapshot

节点若需被工程 save/load 或 Snapshot 正确召回，应重写：

- `save()` — 序列化全部需恢复的状态
- `load()` — 异步初始化（如解码器、设备连接）完成后，再恢复播放 / 连接等运行时状态

### JS节点

- **CustomScriptNode**：在扫描目录放置 JS，通过元数据声明 `name`、`inputs`、`outputs` 与 UI

### 时间轴片段

参考 `src/Clips/VideoClip` 等，实现 `AbstractClipDelegateModel`。

### WebInterface 卡片

参考 [`WebInterface/docs/third-party-cards.md`](WebInterface/docs/third-party-cards.md)：在 `src/panels/lovelace/cards/` 新建 `hui-xxx-card.ts`，实现 `LovelaceCard` 接口并在 `register-cards.ts` 中注册。

---
## 示例
### 表演控制
![表演控制](res/images/example1.png)
### 图像识别表演控制
![image.png](res/images/image.png)
### web Dashboard
![image2.png](res/images/image2.png)
### web Dashboard
![image1.png](res/images/image1.png)
### ISF+Vioso
![image3.png](res/images/image3.png)
### Video+Auido+VST3
![image4.png](res/images/image4.png)
### 

## 路线图

- [ ] 优化性能与长时间运行稳定性
- [x] 扩展 GPU 特效节点（**Vioso** Warp+Blend、**ISF** 着色器）
- [ ] 继续扩展节点类型（音频 / 视频 / 控制 / 设备对接）
- [ ] 增强时间轴功能（编辑体验、同步精度）
- [x] 重构 Dashboard / 网页控制台（WebInterface，Lit + Lovelace 布局）
- [x] 媒体库分类细化（含 Vioso / ISF / Documents / Gestures，分组默认折叠）
- [x] 零训练手势识别（Gesture 节点 + GestureRecorder 录制工具，模板匹配）
- [ ] 统一节点 `save()/load()` 与 Snapshot 兼容性
- [ ] 优化交互与文档体系

---

## 许可证与致谢

Copyright © 2008–2026 WuBin. All rights reserved.

本项目使用了第三方开源项目及 SDK，声明与致谢见 [`res/README.md`](res/README.md)。
