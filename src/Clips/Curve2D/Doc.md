# Curve2D 片段

Curve2D 二维曲线片段（时间轴片段类型，type = `"Curve2D"`）——【2026-12-07 曲线三维分化】新增，结构对齐 Curve3D 插件基准；界面对齐节点体系 `src/Nodes/CurvesNode/` 的 Curve2D 节点（Curve2DEditor XY 正交编辑器复制自 `CurvesNode/Core`）。

## 功能

- **定位**：只在时间轴中存在——无媒体文件、无画布呈现（`asset_id` 恒空）；播放头推进时按帧求值曲线上当前位置并逐条发送 OSC（表达式空 = List [x,y]，经 parseOSC 入状态广播链，WS 8992 出站即达外部/控件联动）。
- **曲线数据**：`ms::Clip.clip_data` 存 `{"points":[[x,y,0],...],"closed":bool,"messages":[...]}`——与 Curve3D/Curve1D 三态同构（z 恒 0），维度只改求值投影；closed 可闭合（平面回路语义）。
- **算法** `CurvePath`：向心 Catmull-Rom（kCentripetalAlpha=0.5）+ 每段 kSteps=24 弧长取样 + `positionAtFraction(fraction)` 二分查找——与 Curve3D 同一份副本（五份有意副本家族）。
- **模型** `Curve2DClipModel`：纯时间轴块（蓝 #3a86ff + 标题，可拖拽调长）——曲线形状与实时播放位置全在属性面板 Curve2DClipSection/Curve2DEditor 查看。
- **专属编辑区** `Curve2DClipSection`：二维曲线组（添加点/删除点/适应视图/闭合 checkbox + Curve2DEditor QPainter 正交视口 + FloatDragValueWidget X/Y 坐标 + 读出）+ 输出消息组（$x/$y/$percent/$frame 注入；空表达式 = List [x,y]）+ 测试发送（50% 进度求值一帧）。
- **编辑回写**：800ms 轮询 diff `currentJson()`，变更经 `ctx.on_edited` → 宿主落定 + 广播（diff 相同跳过，无回环）。
- **播放头回显**：`refreshPlayhead(qint64)` 经 `panel_refs_` 按名鸭子分派（插件边界），25ms 节流 + fraction 短路 + 单发补尾帧（CPU 治理同 Curve3D）。

## 结构（对齐 Curve3D 插件同构）

| 文件 | 职责 |
|---|---|
| `CurvePath.hpp/.cpp` | 曲线算法（五份有意副本之一，权威在 Curve3D；哨兵校验） |
| `CurvePalette.hpp` | 视口配色（五份有意副本之一） |
| `Curve2DEditor.hpp/.cpp` | XY 正交曲线编辑器（复制自 `CurvesNode/Core`，两份副本，QPainter 非 GL） |
| `Curve2DClipModel.hpp` | 类型专属模型（纯时间轴块） |
| `Curve2DClipSection.hpp/.cpp` | 曲线编辑区（属性面板第 3 页；与 Curve3D/Curve1D Section 为结构副本——改动三区同步） |
| `PluginDefinition.hpp/.cpp` | 插件定义（`CLIP_TYPE "Curve2D"`、display `曲线 2D`、无媒体绑定） |
| `CMakeLists.txt` | 独立 target（`plugin_curve2d` → `bin/plugins/TimeLine/curve2d.plugin`；QPainter 视口无 OpenGL 链） |

## 加载（磁盘驱动，零内置兜底）

`WorkScenePluginLoader` 扫描 `bin/plugins/TimeLine/*.plugin`——删 `curve2d.plugin` = Curve2D 类型不存在。宿主侧（`QtTimelineModelAdapter`）：`isHostMediaType` 白名单注册；`rebuildSendSnapshot` 进播放快照（CurveSeq + `dim=2`：$x/$y 注入求值、空表达式 List [x,y]、不注入 $z）。SceneLoader 侧 `no_media_clip` 豁免素材校验。

副本同步哨兵：`python tools/audit/check_curve_copies.py`。

---

## 属性面板

三页式面板装配与 schema 化设计见 [`../../Common/ClipPanelBase/Doc.md`](../../Common/ClipPanelBase/Doc.md)。动画页整页隐藏（无 transform 语义，`tweenExposure={false,{}}`）。
