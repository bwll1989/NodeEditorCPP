# Curve3D 片段

Curve3D 三维曲线片段（时间轴片段类型，type = `"Curve3D"`）——原 Curve 片段（2026-12 用户定案移植）在【2026-12-07 曲线三维分化】中改名，与新增的 Curve2D/Curve1D 构成曲线片段家族（三类型 = 三独立插件，对齐「目录名 = clipType()」硬约定）。

## 功能

- **定位**：只在时间轴中存在——无媒体文件、无画布呈现（`asset_id` 恒空）；播放头推进时按帧求值曲线上当前位置并逐条发送 OSC（表达式空 = List [x,y,z]，经 parseOSC 入状态广播链，WS 8992 出站即达外部/控件联动）。
- **曲线数据**：`ms::Clip.clip_data`（JSON 字符串，随场景 pb 分发）存 `{"points":[[x,y,z],...],"closed":bool,"messages":[...]}`——points/closed 为 CurvePath 状态，messages 为 OSCMessageListWidget save 兼容格式（曲线家族三态同构，维度只改求值投影）。
- **算法** `CurvePath`：向心 Catmull-Rom（kCentripetalAlpha=0.5）+ 每段 kSteps=24 弧长取样 + `positionAtFraction(fraction)` 二分查找——播放期以片段内进度（μs 域折算 fraction）取 `glm::dvec3`。
- **模型** `CurveClipModel`：继承 BaseClass 的 `SceneClipModel`——蓝色块（#3a86ff，曲线家族同色）、`RESIZEABLE=true`（拖拽改变曲线播放时长）。本模型收敛为【纯时间轴块】（用户定案：片段上不显示曲线——曲线形状与实时播放位置全在属性面板专属区 CurveClipSection/CurveViewport 查看）：`paint` = 基类背景 + 标题。
- **专属编辑区** `CurveClipSection`：三维曲线组（添加点/删除点/适应视图/闭合 checkbox + CurveViewport OpenGL 视口 + FloatDragValueWidget X/Y/Z 坐标 + 读出）+ 输出消息组（hint + OSCMessageListWidget + 测试发送按钮），属性面板第 3 页。
- **编辑回写**：800ms 轮询 diff `currentJson()`，变更经 `ctx.on_edited` → `notifyClipEdited(mirror_payload=true)` → `setClipPayload` + `rebuildSendSnapshot` 闭环。
- **旧存档兼容**：SceneLoader 载入归一 `type == "Curve" → "Curve3D"`（保存即迁移）；宿主 `isHostMediaType`/`rebuildSendSnapshot` 保留 `"Curve"` 串防御（改名前存档）。

## 结构（对齐 Control/Mapping 插件同构）

| 文件 | 职责 |
|---|---|
| `CurvePath.hpp/.cpp` | 曲线算法（五份有意副本之一，权威在本目录；哨兵 `tools/audit/check_curve_copies.py`） |
| `CurvePalette.hpp` | 视口配色（五份有意副本之一） |
| `CurveViewport.hpp/.cpp` | OpenGL 曲线视口（三份副本，权威在本插件；`.cpp` 允许 i18n 差异） |
| `CurveClipModel.hpp` | 类型专属模型（纯时间轴块） |
| `CurveClipSection.hpp/.cpp` | 曲线编辑区（属性面板第 3 页；与 Curve2D/Curve1D 的 Section 为结构副本——改动须三区同步） |
| `PluginDefinition.hpp/.cpp` | 插件定义（class `Plugin` : `ClipPlugInterface`，`CLIP_TYPE "Curve3D"`） |
| `CMakeLists.txt` | 独立 target（`plugin_curve3d` → `bin/plugins/TimeLine/curve3d.plugin`，另链 MediaCore/GUIElements/OscListWidget/StatusContainer/Qml/OpenGL/OpenGLWidgets） |

## 加载（磁盘驱动，零内置兜底）

`WorkScenePluginLoader` 扫描 `bin/plugins/TimeLine/*.plugin`——删 `curve3d.plugin` = Curve3D 类型不存在。宿主侧（`QtTimelineModelAdapter`）：`isHostMediaType` 白名单注册 Add Item 类型（Curve3D/Curve2D/Curve1D + 改名前 `"Curve"` 防御）；`rebuildSendSnapshot` 解析曲线片段进播放快照（`SendScheduler` CurveSeq + `dim=3`：[start,end] 双闭、帧域去重、$x/$y/$z 注入求值，空表达式 List [x,y,z]）。SceneLoader 侧 `no_media_clip` 豁免素材校验。

## 曲线片段家族（2026-12-07 三维分化）

| 类型 | 几何 | 输出投影 | 表达式变量 | 空表达式载荷 | 算法 |
|---|---|---|---|---|---|
| **Curve3D** | 三维空间曲线（可闭合） | [x, y, z] | `$x/$y/$z/$percent/$frame` | List [x,y,z] | 向心 Catmull-Rom + 弧长 |
| **Curve2D** | XY 平面曲线（z 恒 0） | [x, y] | `$x/$y/$percent/$frame` | List [x,y] | 向心 Catmull-Rom + 弧长 |
| **Curve1D** | 函数包络 y=f(progress)（强制开放） | 单值 | `$value/$percent/$frame` | List [value] | Fritsch-Carlson 单调插值 |

副本同步哨兵：`python tools/audit/check_curve_copies.py`（CurvePath×5/CurveViewport×3/Curve2DEditor×2/Curve1DCore×2/Curve1DEditor×2 + SendScheduler 复刻段特征 + 版本戳）。

---

## 属性面板

三页式面板装配与 schema 化设计见 [`../../Common/ClipPanelBase/Doc.md`](../../Common/ClipPanelBase/Doc.md)。动画页整页隐藏（无 transform 语义，`tweenExposure={false,{}}`）。
