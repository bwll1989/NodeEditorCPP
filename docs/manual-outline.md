# MergeLink 用户帮助文档（用户手册）大纲 v2 — 细化版

> **执行状态（2026-12-16）**：✅ 无截图版正文已全部完成。
> - 手册源文件：`docs/manual/`（24 页，持久目录——构建脚本 `build_mkdocs.py` 的 `copy_manual()` 会把它拷入 mkdocs_src 再构建，构建不会删除源）
> - 截图占位：正文中 `![](../assets/images/manual/xxx.png)` + `<!-- TODO(截图) -->` 注释；补图时把 PNG 放 `docs/assets/images/manual/`（命名见该目录 README.md 清单），重跑 `python build_mkdocs.py` 即消失 warning 并上图
> - MCP 章按需求暂缓（外部控制总览中仅保留一句指引 mcp/USER-GUIDE.md）
> - 构建脚本改动：`build_nav()` 增加用户手册 nav 分组；`copy_manual()` 新增；截图工具 `tools/manual_screenshot.py` 输出目录改指 `docs/assets/images/manual/`
>
> 以下为原大纲（章节-实现对照）：


---

## 第一部分 认识 MergeLink

### 1. 手册首页 `manual/index.md`
- 1.1 产品定位：节点式可视化编程引擎——多媒体演出 / 展厅 / 舞台控制；对标 TouchDesigner / Disguise / Watchout 的使用直觉
- 1.2 三大核心概念：**节点图（数据流）**、**时间轴（Timeline）**、**媒体库**
- 1.3 能做什么：视频播放/拼接/融合输出、音频处理路由、灯光 DMX/Art-Net、串口/网络设备控制、AI 视觉（ONNX）、网页/手机远程控台、AI 对话搭图（MCP）
- 1.4 手册导览（章节地图）+ 术语表（节点图/DataFlow、端口、变量、同步源、Universe、SubFlow…）
- 【截图】`main-overview.png` 主界面全景（打开示例工程后，含面板标注）

### 2. 安装与启动 `manual/getting-started.md`〔main.cpp / install.iss / CrashDump〕
- 2.1 系统要求：Windows 10/11 x64、VC++ 2015-2022 运行库（附 VC_redist.x64 安装说明）、独立显卡建议
- 2.2 首次启动流程：启动画面 → 主窗口；单实例机制（重复双击自动唤起已有窗口）
- 2.3 数据目录约定：`文档\MergeLink\`（Cfg/Logs/Medias/Recovery 等）——用户不需要碰，但 FAQ 要引用
- 2.4 首次配置：主题（浅色/深色，重启生效）、界面语言（简中/繁中/EN，重启生效）
- 2.5 异常恢复：非正常退出后再次启动弹「恢复自动保存」对话框（选择恢复/丢弃的行为说明）
- 【截图】splash.png、recover-dialog.png

### 3. 界面导览 `manual/interface-tour.md`〔MainWindow.cpp / ADS 布局〕
- 3.1 主窗口布局总览：菜单栏（文件/编辑/视图/插件/工具/关于）+ 6 个停靠面板
- 3.2 各面板一句话职责表：节点编辑器 / 预览画布 / 时间轴 / 终端显示 / 媒体库 / 计划任务
- 3.3 停靠操作：拖拽标题栏移动、浮动、并排/标签化组合；左侧竖条（收起态）唤出
- 3.4 布局管理：视图 → 保存为默认布局 / 重置默认布局；布局随工程持久化
- 【截图】main-overview.png、dock-float.png（拖拽停靠示意）、dock-tabs.png（标签组合并）

---

## 第二部分 快速上手

### 4. 5 分钟上手：搭一条媒体播放链 `manual/quick-start.md`（教程主线，逐步截图）
- 4.1 认识节点编辑器：滚轮缩放、拖拽平移、框选多选、画布右键
- 4.2 创建第一个节点：画布右键 → 创建菜单（三栏：分类列表 / 节点列表 / 底部说明栏）
  - 底部说明栏机制：悬停节点自动显示摘要（读 `help-index.json`）→ 点「打开帮助」跳浏览器全页文档
- 4.3 连线：从输出口拖到输入口；端口颜色/形状=类型（AudioData / ImageData / VariableData / SyncData / Trigger）；删除连线
- 4.4 调参数：选中节点 → 右侧属性面板；节点画布内嵌控件与属性面板的关系
- 4.5 看结果：接 Image Display（预览）/ Window Display（窗口输出）
- 4.6 保存（Ctrl+S）→ 打开（Ctrl+O）→ 最近打开
- 【截图】node-create-menu.png、node-help-popup.png、node-wire.png、node-props.png、quick-start-finished.png

### 5. 工程管理 `manual/project.md`〔ProjectPersistence / ProjectSnapshotBuilder〕
- 5.1 .flow 工程文件是什么（JSON，含节点/连线/媒体引用）
- 5.2 打开 / 保存 / 保存为 / 最近打开（设置里可调最近数量）
- 5.3 自动保存：默认开启、60s 间隔（可改/可关）；Recovery 机制与恢复对话框
- 5.4 媒体引用约定：相对媒体库目录，工程不内嵌大文件——拷贝工程需带媒体或迁移媒体库
- 5.5 示例工程在哪（example/ 目录，见附录 C）

---

## 第三部分 核心面板逐个讲

### 6. 节点编辑器（数据流画布）`manual/node-editor.md`〔NodeWidget/ / SceneCanvasWidget / NodeCreateSceneMenu〕
- 6.1 画布手势与选择：缩放/平移/框选/单选/多选
- 6.2 创建节点的途径：①画布右键创建菜单 ②节点库面板 ③菜单「新建节点」
- 6.3 创建菜单详解：左侧分类（与节点库标签一致）→ 中间节点列表 + 筛选 → 底部「节点说明」悬停摘要与帮助链接
- 6.4 连线规则：方向、类型匹配（颜色区分 AudioData/ImageData/VariableData/SyncData）、可编辑端口（端口数增删）
- 6.5 撤销/还原：Ctrl+Z / Ctrl+Y（场景作用域）
- 6.6 编辑模式（编辑菜单 → 编辑模式）：锁定画布防误触
- 6.7 清空数据流（编辑菜单，危险操作）
- 6.8 节点右键与节点内嵌 UI（波形显示等，举例 Audio Decoder）
- 【截图】node-create-menu.png、node-connect.png、node-locked.png

### 7. 节点分类速查 `manual/node-categories.md`（桥接 210 页节点参考的"地图"页）
- 10 大类一览表（源码 registerModel 第二参数已核对）：Audio / Connect / Controls / Devices / DMX / Image / ONNX / Other / Property / Variable
- 每类 2~3 个代表节点 + 一句话典型用途；「如何读节点文档」（端口表/属性表/OSC 地址约定）
- Advance 授权节点标识（如 AJT 系列）
- 【截图】node-library-panel.png

### 8. 媒体库 `manual/media-library.md`〔MediaLibraryWidget/ HapImportChoiceDialog〕
- 8.1 面板与分类树：视频/音频/图片/3D 模型/文档/子流程/游戏 ROM/手势库
- 8.2 导入文件 / 导入文件夹；列表操作（删除选中/清空/刷新/展开折叠/在资源管理器中显示）
- 8.3 视频导入三选对话框：**HAP5（推荐 GPU 直传）** / FAP（专有格式）/ 保持原格式；「记住为默认，不再询问」与设置联动
- 8.4 转码进度与状态列；就绪后可被 Video Decoder / Audio Decoder 等节点引用
- 8.5 媒体库存放位置与工程引用关系（相对路径）
- 【截图】media-library.png、import-video-dialog.png

### 9. 时间轴 `manual/timeline.md`〔TimeLineWidget + DefaultTimeLineToolBar + docs 曲线家族定案〕
- 9.1 两个时间轴：主窗口底部「时间轴」面板 vs 节点图里的 TimeLineNode——什么时候用哪个
- 9.2 工具栏：播放/暂停（空格）、停止、当前帧（Ctrl+拖拽绑定地址）、循环、添加轨道
- 9.3 快捷键：Ctrl+←/→ 逐帧；Shift+←/→ 上/下一个素材；Delete 删除轨道
- 9.4 轨道与片段：添加/删除轨道、片段拖放/裁剪/对齐
- 9.5 曲线剪辑（Curve1D/2D/3D）：1D 数值曲线 / 2D 路径 / 3D 关键帧 的适用场景
- 9.6 时间轴与节点图联动（时间轴作同步主机：A/V Decoder、TimeLineAudioBus 跟随）
- 【截图】timeline-overview.png、timeline-toolbar.png（crop）、timeline-clips.png

### 10. 预览画布 `manual/preview-canvas.md`〔PreviewCanvasWidget / SceneCanvasWidget〕
- 10.1 2D 模式：舞台取景（画布像素左上原点）、对象摆放
- 10.2 3D 模式：右键菜单（orbit 旋转会话已退役，右键即菜单）
- 10.3 预览帧率上限（设置→常规，默认 15）
- 10.4 场景撤销/重做（Ctrl+Z/Y，独立于节点图）
- 【截图】preview-canvas.png、preview-contextmenu.png

### 11. 终端显示与计划任务 `manual/console-scheduler.md`〔ConsoleWidget / CalendarWidget〕
- 11.1 终端显示：日志滚动、级别过滤、清空日志（编辑菜单）
- 11.2 计划任务面板：日历视图 + 任务列表；添加任务 / 清空全部（触发行为写作时核 TaskEditPopup）
- 【截图】console.png、schedule-task.png

---

## 第四部分 外部控制与集成（面向集成商/进阶用户）

### 12. 外部控制总览 `manual/external-control.md`〔ExternalControl/protocol.md〕
- 12.1 四条外控通道总览表：OSC（UDP 8990/8991）、MQTT（1883，flow/control、flow/feedback）、HTTP+WebSocket（8992）、Art-Net/LTC/MTC 时码
- 12.2 **OSC 地址规范**（全书最重要一节）：`/dataflow/{别名}/{节点ID}/{属性}`，举例 Audio Decoder 的 play/loop/gain/progress
- 12.3 状态反馈与按需查询（WebSocket `query` 协议，JSON 示例）
- 12.4 导出动作（ActionRegistry / ExportActionDialog）——把属性导出为可映射动作（写作时核 UI）

### 13. Web 远程控制台 `manual/web-console.md`〔WebInterface/ + protocol.md〕
- 13.1 开启与访问：HTTP 端口 8992、访问密码（设置→WEB）、工具菜单 → 打开网页控制台（Ctrl+Alt+H）
- 13.2 网页界面：仿 Home Assistant 卡片控台（View → Section → Card）、布局保存/载入
- 13.3 WebSocket 协议摘要：状态广播 / 控制指令 / 按需查询（JSON 例）
- 13.4 HTTP API 摘要：媒体/Flow 上传下载、布局存取、鉴权（详表链 protocol.md）
- 13.5 MergeLinkViewer 桌面壳（大屏/触控安装模式）
- 【截图】web-console.png、web-console-layout.png

### 14. OSC / MQTT 控制 `manual/osc-mqtt.md`
- 14.1 OSC：控制端口/反馈端口/内部主机（设置→OSC）
- 14.2 MQTT：启用、host/port/账号、主题 payload 约定（flow/control、flow/feedback）
- 14.3 与 Dify 等 AI 平台联动（example/DifyMqttControl 引路）

### 15. Art-Net / DMX / 时间码 `manual/artnet.md`
- 15.1 全局 Art-Net 设置（发送 50fps、合并模式）
- 14.2 DMX 链路概念图：DMX Universe → Artnet Out / DMX Device / GDTF Fixture
- 14.3 时间码家族：LTC/MTC/Art-Net TC 的 Generator/Decoder 配对（时钟同步主线）
- 14.4 Artnet 记录器工具（工具菜单）〔ArtnetRecorder.exe〕

### 16. AI 集成：mergelink-mcp 对话搭图 `manual/ai-mcp.md`〔mcp/README.md + USER-GUIDE.md〕
- 16.1 是什么：MCP 服务器把节点图暴露给 AI 客户端（WorkBuddy / Claude Desktop），对话式搭图/调参
- 16.2 19 个工具速览（get_current_graph / apply_graph / graph_add_node / tasks_add / send_command / search_nodes…）
- 16.3 三步接入：Python 依赖 → 客户端 mcp.json 配 run_server.py → 对话搭图
- 16.4 安全与备份：apply_graph 自动备份到 mcp/backups/
- 正文精简，细节链接 mcp/USER-GUIDE.md，避免双维护

---

## 第五部分 显示输出与部署

### 17. 输出到屏幕 `manual/display-output.md`
- 17.1 本机输出：Window Display / Image Out / 全屏
- 17.2 采集与推流：Capture、RTSP、NDI、Spout（指向节点页）
- 17.3 投影融合/异形：MPCDI、Vioso（指向节点文档）

### 18. 显示端与多机部署（进阶）`manual/display-deployment.md`〔MediaServer 文档组〕
- 18.1 架构：编辑端（MergeLink）↔ 显示端（Runtime / display web / 安卓播放器）
- 18.2 端口速查表：UDP 17001 / HTTP 17002 / display 17100 / 外控 8992 / OSC 8990-8991 / MQTT 1883
- 17.3 配对与时钟同步（SNTP、跨机 epoch 法）；DisplayController 节点
- 17.4 无头运行（headless Runtime）与开机自启思路

---

## 第六部分 系统与维护

### 19. 系统设置逐页详解 `manual/settings.md`〔SettingWidget.cpp 已核对全字段〕
- 19.1 常规：主题浅/深（重启生效）、语言（简中/繁中/…）、导入视频默认处理、自动保存+间隔、全局时钟频率（固定 50 帧，只读）、音频输出延时（帧）、最近文件数量
- 19.2 WEB：HTTP 端口 8992、网页访问密码
- 19.3 OSC：反馈主机/端口、控制端口、内部主机、启用开关
- 19.4 MQTT：启用/主机/端口/账号/主题
- 19.5 Artnet：发送帧率、合并模式
- 19.6 日志：最大条数/保存条数
- 19.7 授权页：查看/导入授权
- 【截图】settings-general.png … settings-license.png ×7

### 20. 插件管理器 `manual/plugins.md`〔PluginsManagerWidget〕
- 插件列表与状态、打开插件文件夹（Ctrl+Alt+P）、内置节点与插件节点的关系

### 21. 授权与版本差异 `manual/license.md`
- 免费版 vs Advance：哪些节点需要授权（⚠️ 标记体系，如 AJT 系列）
- 授权入口（设置→授权）、激活流程、常见问题

### 22. 数据目录与工程迁移 `manual/data-directories.md`
- `文档\MergeLink\`：媒体库、Cfg/Settings.ini、Logs/、Recovery/
- 工程换机迁移清单（.flow + 媒体库相对路径 + 授权）

---

## 附录

### A. 快捷键速查 `manual/shortcuts.md`（源码核对版）
| 快捷键 | 作用 | 作用域 |
|---|---|---|
| Ctrl+O / Ctrl+S / Ctrl+Shift+S | 打开 / 保存 / 保存为 | 全局 |
| Ctrl+Alt+H | 打开网页控制台 | 全局 |
| Ctrl+Alt+P | 打开插件文件夹 | 全局 |
| F1 | 帮助 | 全局 |
| Ctrl+Z / Ctrl+Y（Ctrl+Shift+Z） | 撤销 / 重做 | 预览画布 |
| 空格 | 播放/暂停 | 时间轴 |
| Ctrl+← / Ctrl+→ | 前 / 后一帧 | 时间轴 |
| Shift+← / Shift+→ | 上 / 下一个媒体 | 时间轴 |
| Delete | 删除选中轨道 | 轨道列表 |
| Ctrl+Space | 代码补全 | JS 编辑器 |

### B. FAQ 与故障排除 `manual/faq.md`
- 启动类：缺 DLL/白屏 → 装 VC_redist；中文路径建议
- 单实例：重复启动没反应 = 已有实例在跑
- 音频无输出：设备/链路/采样率排查顺序
- 视频导入卡顿：HAP5 转码建议、ffmpeg.exe 缺失提示
- 显示端/控制台连不通：端口表 + 防火墙 + 密码
- 授权不生效：Advance 节点标 ⚠️
- 日志在哪：文档\MergeLink\Logs + 终端显示面板

### C. 示例工程导览 `manual/examples.md`
example/ 20 组：Artnet controls / Artnet to Reaper / ArtnetPlayback / Audio Analyzer / Audio Play / AudioMatrix / DataMappings / DifyMqttControl / JSScripts / MCPInterfaceTest / NDI in and out / NDV Control / PJLink / Signal Condition / Signal Count / Signal hold / TSETL / calculator / capture camera / screenshot——每个：打开方式 + 一句话用途 + 涉及节点

### D. 节点参考索引（现有 nodes/ 210 页）
- 命名规则（registerModel 注册名/别名）、分类标签、help-index.json 直链机制

### E. 术语表（可并入首页，视篇幅）

---

## 截图清单 v2（tools/manual_screenshot.py 待解锁后执行）

| # | 文件名 | 触发方式 | 备注 |
|---|--------|----------|------|
| 1 | main-overview.png | 打开 example/Audio Play 后主窗口全景 | 最大化 |
| 2 | node-create-menu.png | 画布空白处右键 | 三栏菜单 |
| 3 | node-help-popup.png | 菜单内悬停节点 | 底部说明栏 |
| 4 | node-props.png | 选中节点后属性面板 | |
| 5 | node-library.png | 节点库面板展开 | |
| 6 | media-library.png | 点开左侧竖条「媒体库」 | 有素材 |
| 7 | import-video-dialog.png | 媒体库导入 mp4 | 三选对话框 |
| 8 | timeline-overview.png / -toolbar.png | 含时间轴的示例工程 | |
| 9 | preview-canvas.png | 预览画布标签 | |
| 10 | menu-{file,edit,view,plugins,tools,help}.png ×6 | Alt 菜单导航 | 或坐标点击 |
| 11 | settings-*.png ×7 | 工具→系统设置 | 逐页 |
| 12 | web-console.png | 浏览器 127.0.0.1:8992 | |
| 13 | recover-dialog.png | 强杀后重启 | DWM 黑屏则放弃改文字描述 |
| 14 | plugins-manager.png | 插件→插件管理器 | |

## 执行顺序（解锁屏幕后）
1. `manual_screenshot.py` 按清单批量截图（菜单 Alt 导航/坐标点击；设置页逐页）
2. 按 v2 大纲逐章写 `docs/mkdocs_src/manual/**/*.md`（图片相对路径 `../assets/images/manual/`）
3. `mkdocs.yml` 增 nav：手册置于节点文档之前；FAQ/快捷键/示例进附录区
4. `python build_mkdocs.py` 构建；核对 help-index.json 是否补手册页条目（软件内直达）
5. 校验 docs/html/ → 交付

## 已知风险与待核实项
- recover-dialog 截图可能 DWM 黑屏 → 备选文字描述
- 9.5 曲线三族剪辑、12.4 ActionRegistry 导出动作的 UI 细节写作时再核源码
- 「编辑模式」锁定行为、多场景标签（DataflowViewsManger）需实测后落笔
- 端口表以 ConstantDefines.h + protocol.md 为准，写作时二次核对
