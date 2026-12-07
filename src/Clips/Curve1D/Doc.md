# Curve1D 片段

Curve1D 一维曲线片段（时间轴片段类型，type = `"Curve1D"`）——【2026-12-07 曲线三维分化】新增，函数包络语义 y = f(progress)；界面对齐节点体系 `src/Nodes/CurvesNode/` 的 Curve1D 节点（Curve1DEditor/Curve1DCore 复制自 `CurvesNode/Core`）。

## 功能

- **定位**：DAW 包络/自动化语义——X 轴即片段内进度（0~1），Y 轴即输出值；播放头推进时按帧取 `value = f(progress)` 并逐条发送 OSC（表达式空 = List [value]，经 parseOSC 入状态广播链，WS 8992 出站即达外部/控件联动）。
- **曲线数据**：`ms::Clip.clip_data` 存 `{"points":[[x,y,0],...],"closed":false,"messages":[...]}`——与 Curve3D/Curve2D 三态同构（x=进度 0~1、y=值、z 恒 0；closed 键保留但恒 false，函数曲线无闭合语义）；载入后 `normalizeCurve1D` 归一（X 升序 + 钳制 0~1 + 强制开放）。
- **算法** `Curve1DCore`：Fritsch-Carlson 单调三次插值——关键点之间严格单调、不过冲、不回弯（参数化 Catmull-Rom 的 X 分量在长短段相邻时会过冲回弯成"钩子"，不适合包络）；`curve1DValueAt(path, progress)` 端外 hold、X 重合段=垂直跳变取后值；`curve1DSamplePolyline` 与求值同一实现（绘制与输出严格一致）。
- **模型** `Curve1DClipModel`：纯时间轴块（蓝 #3a86ff + 标题，可拖拽调长）——包络形状与实时播放位置全在属性面板 Curve1DClipSection/Curve1DEditor 查看。
- **专属编辑区** `Curve1DClipSection`：一维函数曲线组（添加点/删除点/适应视图=fitY + Curve1DEditor 函数图视口（X 轴百分比刻度 0~100（`setPercentX(true)`，片段侧专用；节点侧默认秒刻度）、Y 刻度画在绘图区右缘外侧、无图例（单击曲线切换目标））+ FloatDragValueWidget X（0~100，显示层百分比，读写 ×100/÷100 换算）/Y（值，±1e9 实际无限制）+ 测试发送）+ 输出消息组（$value/$percent/$frame 注入；空表达式 = List [value]）。
- **编辑回写**：800ms 轮询 diff `currentJson()`，变更经 `ctx.on_edited` → 宿主落定 + 广播（diff 相同跳过，无回环）。
- **播放头回显**：`refreshPlayhead(qint64)` 经 `panel_refs_` 按名鸭子分派（插件边界），25ms 节流 + fraction 短路 + 单发补尾帧（CPU 治理同 Curve3D）；X 轴恒为百分比刻度（0~100），不随片段时长变化。

## 结构（对齐 Curve2D/Curve3D 插件同构）

| 文件 | 职责 |
|---|---|
| `CurvePath.hpp/.cpp` | 数据底座（五份有意副本之一，权威在 Curve3D；1D 只用其点表/JSON，不用弧长取样） |
| `CurvePalette.hpp` | 视口配色（五份有意副本之一） |
| `Curve1DCore.hpp/.cpp` | 单调插值算法层（复制自 `CurvesNode/Core`，两份副本，纯数据无 GUI；⚠ SendScheduler.cpp 内 buildCurveMono/curveMonoEval 为其复刻——改算法三处同步） |
| `Curve1DEditor.hpp/.cpp` | 函数图/包络编辑器（复制自 `CurvesNode/Core`，两份副本，QPainter 非 GL） |
| `Curve1DClipModel.hpp` | 类型专属模型（纯时间轴块） |
| `Curve1DClipSection.hpp/.cpp` | 包络编辑区（属性面板第 3 页；与 Curve3D/Curve2D Section 为结构副本——改动三区同步） |
| `PluginDefinition.hpp/.cpp` | 插件定义（`CLIP_TYPE "Curve1D"`、display `曲线 1D`、无媒体绑定） |
| `CMakeLists.txt` | 独立 target（`plugin_curve1d` → `bin/plugins/TimeLine/curve1d.plugin`；QPainter 视口无 OpenGL 链） |

## 加载（磁盘驱动，零内置兜底）

`WorkScenePluginLoader` 扫描 `bin/plugins/TimeLine/*.plugin`——删 `curve1d.plugin` = Curve1D 类型不存在。宿主侧（`QtTimelineModelAdapter`）：`isHostMediaType` 白名单注册；`rebuildSendSnapshot` 进播放快照（CurveSeq + `dim=1`：快照采纳期预构建 CurveMono 切线表——与节点版每帧重建不同，worker 侧一次构建；`curveMonoEval` 求值单值、$value 注入、不注入 $x/$y/$z、空表达式 List [value]）。SceneLoader 侧 `no_media_clip` 豁免素材校验。

⚠ **主程序禁含插件/节点源铁律**：`SendScheduler.cpp` 匿名 ns 内 `buildCurveMono/curveMonoEval/defaultCurve1DPoints` 为 Curve1DCore.cpp 的逐位同源复刻——改算法须两侧同步（哨兵脚本锚定特征注释）。

副本同步哨兵：`python tools/audit/check_curve_copies.py`。

---

## 属性面板

三页式面板装配与 schema 化设计见 [`../../Common/ClipPanelBase/Doc.md`](../../Common/ClipPanelBase/Doc.md)。动画页整页隐藏（无 transform 语义，`tweenExposure={false,{}}`）。
