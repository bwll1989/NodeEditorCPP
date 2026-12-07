# Curve 片段

Curve 曲线片段（时间轴片段类型，type = `"Curve"`）——自节点体系 `src/Nodes/TimeLineNode/curveclipmodel.hpp` 移植到 widget 时间线（2026-12 用户定案移植）。

## 功能

- **定位**：只在时间轴中存在——无媒体文件、无画布呈现（`asset_id` 恒空）；播放头推进时按帧求值曲线上当前位置并逐条发送 OSC（表达式空 = List [x,y,z]，经 parseOSC 入状态广播链，WS 8992 出站即达外部/控件联动）。
- **曲线数据**：`ms::Clip.clip_data`（JSON 字符串，随场景 pb 分发）存 `{"points":[[x,y,z],...],"closed":bool,"messages":[...]}`——points/closed 为 CurvePath 状态，messages 为 OSCMessageListWidget save 兼容格式。
- **算法** `CurvePath`：向心 Catmull-Rom（kCentripetalAlpha=0.5）+ 每段 kSteps=24 弧长取样 + `positionAtFraction(fraction)` 二分查找——播放期以片段内进度（μs 域折算 fraction）取 `glm::dvec3`。
- **模型** `CurveClipModel`：继承 BaseClass 的 `SceneClipModel`——蓝色块（#3a86ff，节点侧 Curve 原色）、`RESIZEABLE=true`（拖拽改变曲线播放时长）。`paint` 覆写：背景 + 曲线 XY 投影折线预览（min/max 手扫包围盒、等比缩放居中、控制点 3px 方块）+ 标题。
- **专属编辑区** `CurveClipSection`：三维曲线组（添加点/删除点/适应视图/闭合 checkbox + CurveViewport OpenGL 视口 + FloatDragValueWidget X/Y/Z 坐标 + 读出）+ 输出消息组（hint + OSCMessageListWidget + 测试发送按钮），属性面板第 3 页。
- **编辑回写**：800ms 轮询 diff `currentJson()`，变更经 `ctx.on_edited` → `notifyClipEdited(mirror_payload=true)` → `setClipPayload` + `rebuildSendSnapshot` 闭环。

## 结构（对齐 Control/Mapping 插件同构）

| 文件 | 职责 |
|---|---|
| `CurvePath.hpp/.cpp` | 曲线算法（整份复制自 TimeLineNode，自包含；对齐 CurvesNode/Core 副本先例） |
| `CurvePalette.hpp` | 视口配色（复制自 TimeLineNode） |
| `CurveViewport.hpp/.cpp` | OpenGL 曲线视口（复制自 TimeLineNode；需 Qt OpenGL/OpenGLWidgets） |
| `CurveClipModel.hpp` | 类型专属模型 + paint 折线预览 |
| `CurveClipSection.hpp/.cpp` | 曲线编辑区（属性面板第 3 页） |
| `PluginDefinition.hpp/.cpp` | 插件定义（class `Plugin` : `ClipPlugInterface`） |
| `CMakeLists.txt` | 独立 target（`plugin_curve` → `bin/plugins/TimeLine/curve.plugin`，另链 MediaCore/GUIElements/OscListWidget/StatusContainer/Qml/OpenGL/OpenGLWidgets） |

## 加载（磁盘驱动，零内置兜底）

`WorkScenePluginLoader` 扫描 `bin/plugins/TimeLine/*.plugin`——删 `curve.plugin` = Curve 类型不存在。宿主侧（`QtTimelineModelAdapter`）：`isHostMediaType` 白名单注册 Add Item 类型；`rebuildSendSnapshot` 解析 Curve 片段进播放快照（`SendScheduler` CurveSeq：[start,end] 双闭、帧域去重、$x/$y/$z 注入求值）。SceneLoader 侧 `no_media_clip` 豁免素材校验。

---

## 属性面板

三页式面板装配与 schema 化设计见 [`../../Common/ClipPanelBase/Doc.md`](../../Common/ClipPanelBase/Doc.md)。动画页整页隐藏（无 transform 语义，`tweenExposure={false,{}}`）。
