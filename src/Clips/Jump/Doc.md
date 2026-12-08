# Jump 片段

跳转片段（时间轴片段类型，type = `"Jump"`）——2026-12-07 由 Gate 拆分定案（用户拍板：等待与跳转各立片段；等待见 [`../Wait/Doc.md`](../Wait/Doc.md)）。

## 功能

- **定位**：演出跳转点——播放头到达（上升沿）**不停留**，直接跳转到目标 marker（targetUs）。循环、跳段、A-B 结构的实现载体。
- **执行**：控制器 `handleSeekTo`（seek 全链单源：会话广播 + 音频 bus 重锚 + 预览 seekTo + 发送调度线程 poke——与手动拖播放头同一入口）；跳转后链上自动换血（快照重建/解码 seek/display 时钟跳变均为既有机制）。
- **模型** `JumpClipModel`：继承 BaseClass 的 `SceneClipModel`——砖红块（#C25B4E，跳转/断点语义）、`RESIZEABLE=false`、`EMBEDWIDGET=false`、`SHOWBORDER=false`。绘制复用 Control 定稿的 L 形角标；块面文字 `JUMP 跳转→名`（备注名优先）。
- **配置存储** `ms::Clip.clip_data`（pb field 13）：`{"targetUs":N,"targetName":"…"}`。零 proto 变更零安卓同步。
- **专属编辑区** `JumpClipSection`：目标时间（秒，3 位小数）+ 目标标记名；写回 = 800ms 轮询 diff + 三态解析范式。
- **Marker 引用（2026-12-07 实体化；2026-12-08 改活引用）**：标尺 marker 为真实实体（`ms::Timeline.markers`，标尺右键打点/删除、旗标拖拽移位）；本片段面板下拉引用 marker，目标时刻只读显示。**活引用语义（2026-12-08 用户报告拖拽不跟定案）**：marker 拖拽移位后，面板显示（refreshMarkerCombo 同步）与跳转执行（adapter fireJumpCommand 按 targetName 现查）都跟随 marker 现值；`clip_data.targetUs` 快照降级为回退值（marker 删除/改名时兜底），面板显示差值经 800ms poll diff 幂等落回。片段拖拽可吸附 marker 位置。
- **上升沿检测**：宿主适配器 `updateControlTriggers` 同链（250ms 步长护栏 fail-open——循环回绕/大步 scrub 越过不触发）；每次经过自动重新武装。

## 结构（对齐节点插件同构）

| 文件 | 职责 |
|---|---|
| `JumpClipModel.hpp` | 类型专属模型 + L 形角标绘制 + clip_data 镜像（Q_INVOKABLE 访问器） |
| `JumpClipSection.hpp/.cpp` | 目标配置区（属性面板第 3 页） |
| `PluginDefinition.hpp/.cpp` | 插件定义（class `Plugin` : `ClipPlugInterface`） |
| `CMakeLists.txt` | 独立 target（`plugin_jump` → `bin/plugins/TimeLine/jump.plugin`） |

## 加载（磁盘驱动，零内置兜底）

`WorkScenePluginLoader` 扫描 `bin/plugins/TimeLine/*.plugin`——删 `jump.plugin` = Jump 类型不可建。构建/输出约定详见 `../Video/Doc.md`。

---

## 属性面板
三页式面板装配与 schema 化设计见 [`../../Common/ClipPanelBase/Doc.md`](../../Common/ClipPanelBase/Doc.md)。场景全量下发、display 端无渲染 creator（执行在宿主适配器/控制器）；动画页按 schema 可见性隐藏。
