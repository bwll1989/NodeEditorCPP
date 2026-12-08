# Wait 片段

等待片段（时间轴片段类型，type = `"Wait"`）——2026-12-07 由 Gate 拆分定案（用户拍板：等待与跳转各立片段，各司其职；跳转见 [`../Jump/Doc.md`](../Jump/Doc.md)）。

## 功能

- **定位**：演出等待点——播放头到达后**原地暂停**（单源时钟冻结：视频/DMX/OSC/display 全下游自动停），等待即暂停，**无独立放行命令**。
- **放行 = 播放键/空格**（与常规播放共用同一套语义）：武装态下 handlePlay 首行清武装后续行（清武装 → play）；防呆超时到点同路自动放行。无 toolbar 专属键、无 `/go` OSC 地址。
- **模型** `WaitClipModel`：继承 BaseClass 的 `SceneClipModel`——绿色块（#3CB371，原 Gate 色）、`RESIZEABLE=false`、`EMBEDWIDGET=false`、`SHOWBORDER=false`。绘制复用 Control 定稿的 L 形角标。
- **配置存储** `ms::Clip.clip_data`（pb field 13）：`{"timeoutUs":0}`——【2026-12-08 用户定案】"最长保持"属性已删除，恒写 0 = 不限（等待只靠播放键/空格放行）；执行链 gate_timeout 兼容保留（timeoutUs>0 才启动），旧存档打开面板后即被归零。零 proto 变更零安卓同步。
- **专属编辑区** `WaitClipSection`：语义说明（原防呆超时表单，属性已删）；写回 = 800ms 轮询 diff + 三态解析范式。
- **上升沿检测**：宿主适配器 `updateControlTriggers` 同链（`prev < st && now_us >= st` + 250ms 步长护栏 fail-open——循环回绕/大步 scrub 越过不触发）；每次经过自动重新武装。mute/solo 轨道屏蔽复用 `trackFiltered`。
- **与外部时码的冲突**：LTC 跟随模式下不武装（时钟源判断待接入 LTC 时补；规则先立）。

## 结构（对齐节点插件同构）

| 文件 | 职责 |
|---|---|
| `WaitClipModel.hpp` | 类型专属模型 + L 形角标绘制 |
| `WaitClipSection.hpp/.cpp` | 等待说明区（属性面板第 3 页；原超时配置 2026-12-08 删除） |
| `PluginDefinition.hpp/.cpp` | 插件定义（class `Plugin` : `ClipPlugInterface`） |
| `CMakeLists.txt` | 独立 target（`plugin_wait` → `bin/plugins/TimeLine/wait.plugin`） |

## 加载（磁盘驱动，零内置兜底）

`WorkScenePluginLoader` 扫描 `bin/plugins/TimeLine/*.plugin`——删 `wait.plugin` = Wait 类型不可建。构建/输出约定详见 `../Video/Doc.md`。

---

## 属性面板
三页式面板装配与 schema 化设计见 [`../../Common/ClipPanelBase/Doc.md`](../../Common/ClipPanelBase/Doc.md)。场景全量下发、display 端无渲染 creator（执行在宿主适配器/控制器）；动画页按 schema 可见性隐藏。
