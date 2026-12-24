# Condition 条件跳转片段（src/Clips/Condition/）

- **定位**：只在时间轴中存在——无媒体文件、无画布呈现（`asset_id` 恒空）；播放头到达（上升沿，与 Jump 同款 250ms 步长护栏 fail-open）时按 **StatusContainer 当前值**求值条件——成立跳「达成目标」、不成立跳「未达成目标」，各自可选 marker / 回到起点 / 不跳转（直行）。
- **条件源**：`StatusContainer`（外部控制统一状态池——OSC/UDP、HTTP `POST /api/command`、WebSocket 8992、界面控件、曲线片段发送等一切写入均进容器）。地址下拉现取 `instance()->addresses()`，手输新地址直接可用。
- **判定语义**（保守默认）：
  - 地址从未写入 → 条件不成立（走 miss 分支）；`exists` 运算判 `contains(address)`；
  - 数值比较（`QVariant::toDouble`：bool→1/0，数字串可转，OSC 列表/非法串→0.0）；
  - `==/!=` 为精确双精度比较。
- **配置存储** `ms::Clip.clip_data`（pb field 13，零 proto 变更零安卓同步）：
  `{"statusAddress":"/x/y","op":"==","value":N,"metUs":us,"metName":"…","missUs":us,"missName":"…"}`
  —— `metUs/missUs < 0` = 该分支不跳转；`metName/missName` 为 marker 活引用键（拖拽移位后执行按名现查跟随现值，Us 快照仅引用失效兜底）。
- **执行链**：宿主适配器播放头推进链上升沿 → `fireConditionCommand`（求值 + 分支选择 + marker 活引用现查）→ `GlobalEventBus /timeline/master/gate` `{mode:"jump", targetUs}` → 控制器 `handleSeekTo`（与 Jump/手动拖播放头同一入口，会话广播 + 音频重锚 + 预览 + 调度线程 poke）。
- **分支哨兵**：`targetUs < 0` = 不跳转（继续播放）——新建片段默认双分支均不跳，防误拖即跳起点。

## 文件结构（对齐节点插件基准）

| 文件 | 说明 |
|------|------|
| `ConditionClipModel.hpp` | 类型专属模型：琥珀棕 #8D6E63、定长、L 形角标（Jump 同款）、块面文字 "IF 地址 op 值" |
| `ConditionClipSection.hpp/.cpp` | 专属编辑区：状态地址（可编辑下拉+当前值只读显示）+ 运算符 + 数值 + 达成/未达成双目标下拉 |
| `PluginDefinition.hpp/.cpp` | 插件定义（CLIP_TYPE "Condition"，显示名「条件」，分类「控制」，无媒体绑定） |
| `CMakeLists.txt` | 独立 target（`plugin_condition` → `bin/plugins/TimeLine/condition.plugin`，另链 StatusContainer） |

## 加载（磁盘驱动，零内置兜底）

编译产物 `condition.plugin` 落 `bin/plugins/TimeLine/`，宿主 BasePluginLoader 磁盘扫描自动收录——删除插件文件后 Condition 类型不可建（与其他片段类型一致）。
