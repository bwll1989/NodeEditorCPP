# TestPattern —— 测试图调试片段（2026-12-22）

## 定位

内置常用测试图/动态图案的调试片段（用户需求「内置一些常用的测试图或测试视频，
以便调试时使用」）：投影机色彩/几何校准、显示链路延迟测量、多屏对位。

- **类型串**：`TestPattern`（`AssetKind::TestPattern = 9`）
- **产物**：`bin/plugins/TimeLine/testpattern.plugin`（磁盘驱动，删 = 类型不存在）
- **渲染**：`MediaCore/media/PatternMediaSource.{hpp,cpp}` 程序化渲染，
  两端（editor 预览 / display）同源注册——同一载荷逐位一致
- **无文件家族**：与 Text/Live 同模式——`path` 恒空、载荷随场景 pb 分发
  （`PatternPayload{name, speed}` oneof 22 号位）、`AssetDeps` 不拉文件、
  `EditorRuntime` 素材注册/清单推送豁免、工厂无条件注册

## 内置图案

| 协议串 | 名称 | 用途 | 动态 |
|---|---|---|---|
| `smpte` | SMPTE 彩条 | 色彩校准（75% 幅度标准布局 + PLUGE） | 否 |
| `gray` | 灰阶条 | 亮度层次/伽马（16 级） | 否 |
| `grid` | 网格准星 | 几何畸变/对位 | 否 |
| `checker` | 棋盘格 | 对齐参照/分辨率检查 | 否 |
| `scroll` | 滚动条纹 | 延迟测量（RGB 引导条 + 黑白条纹滚动） | 是 |
| `framecount` | 帧计数 | 帧率/延迟校验（帧号 + 时间码，25fps 基准） | 是 |

- 帧尺寸 = 素材 `width/height`（Add Item 默认 1920x1080）
- 速度倍率仅动态图案有效（1.0 = 基准速度；静态图案忽略）
- 未知图案名宽容回退 SMPTE（与 `live_ingest` 同纪律）

## 文件

| 文件 | 职责 |
|------|------|
| `TestPatternClipModel.hpp` | 类型模型（砖红色块，继承 SceneClipModel） |
| `PluginDefinition.hpp/.cpp` | 插件定义（ClipPlugInterface，type="TestPattern"） |
| `TestPatternClipSection.hpp/.cpp` | 属性面板专属区：图案下拉 + 速度倍率 |
| `CMakeLists.txt` | MODULE → `bin/plugins/TimeLine/testpattern.plugin` |

## 消费链（改动 checklist）

- 渲染：`src/Common/MediaCore/media/PatternMediaSource.cpp`（唯一实现，两端同源）
- 工厂注册：`RenderThread.cpp`（display）+ `PreviewSourceAssembly.cpp`（editor 预览），均无条件
- 指纹失效重建：`MediaScheduler::patternFingerprint`（图案名/速度/尺寸）
- 无文件口径：`AssetDeps::is_fileless_asset`、`EditorRuntime` 三处（注册/清单推送）、
  `SceneLoader` R1 空 asset 豁免
- 类型映射：`QtTimelineModelAdapter` typeForKind/kindForType/kindShortName/
  isHostMediaType/自动建素材（Add Item 即建默认 smpte 1920x1080）/装载自愈
- 画布色表：`SceneCanvasWidget::trackKindColor`（砖红 0xD9533C）
- proto：`scene.proto` `ASSET_TEST_PATTERN = 9` + `PatternPayload`（oneof 22）
