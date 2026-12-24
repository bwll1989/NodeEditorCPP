# Condition 条件跳转片段（src/Clips/Condition/）

- **定位**：只在时间轴中存在——无媒体文件、无画布呈现（`asset_id` 恒空）；播放头到达（上升沿，与 Jump 同款 250ms 步长护栏 fail-open）时以**单一状态地址**为 switch 判别子，对条件表**自上而下逐条求值**（类似 switch…case…default）——首条成立的条件跳其目标，全部不成立走 default「未命中」分支，各自可选 marker / 回到起点 / 不跳转（直行）。
- **条件源**：`StatusContainer`（外部控制统一状态池——OSC/UDP、HTTP `POST /api/command`、WebSocket 8992、界面控件、曲线片段发送等一切写入均进容器）。状态地址下拉现取 `instance()->addresses()`，手输新地址直接可用。
- **条件 = JS 表达式**（2026-12-24 用户定案：条件与值合并为单控件，语法对齐 Condition 节点）：
  - 求值引擎 `QJSEngine`；`$input` = 状态地址现值（求值现场注入引擎全局属性，Condition 节点同源）；
  - 示例：`$input > 5`、`$input == 'go'`、`String($input).includes('x')`、`$input >= 10 && $input < 20`；
  - 地址未写入 → 该条不成立（fail-safe，不求值）；表达式错误/异常 → 该条不成立（保守）；结果按 JS 真值判定。
- **配置存储** `ms::Clip.clip_data`（pb field 13，零 proto 变更零安卓同步）：
  `{"address":"/x/y","rules":[{"expr":"$input > 5","targetUs":us,"targetName":"…"}, …],"defaultUs":us,"defaultName":"…"}`
  —— 顶层 `address` = switch 判别子（单一共享观察地址，求值现场注入 `$input`）；条件表自上而下首条为真者生效；`targetUs/defaultUs < 0` = 该分支不跳转；`targetName/defaultName` 为 marker 活引用键（拖拽移位后执行按名现查跟随现值，Us 快照仅引用失效兜底；**内建项「不跳转/回到起点」不落名**）。
  兼容（四代读端迁移链，面板与执行链双端）：v4 `expr` 直读 ← v3 `op+value` 域（组装等义 JS 表达式：`==` 数值→`$input == 5` / 文本→`String($input).toLowerCase() == '…'`；contains 族→`includes/startsWith/endsWith`+toLowerCase；`exists`→`$input !== undefined`）← v2 per-rule address 域（`rules[i].address` 首个非空提升为共享）← v1 扁平域（`statusAddress/op/value/metUs/missUs/missName`，value double→文本再组装）；写回即 v4 新域。
- **执行链**：宿主适配器播放头推进链上升沿 → `fireConditionCommand`（共享地址现值注入 `$input` + 条件表逐条求值 + 命中/default 分支选择 + marker 活引用现查）→ `GlobalEventBus /timeline/master/gate` `{mode:"jump", targetUs}` → 控制器 `handleSeekTo`（与 Jump/手动拖播放头同一入口，会话广播 + 音频重锚 + 预览 + 调度线程 poke）。QJSEngine per-call 栈上创建（上升沿低频；无线程残留）。
- **分支哨兵**：`targetUs < 0` = 不跳转（继续播放）——新建片段默认（空条件 + default 不跳），防误拖即跳起点。

## 文件结构（对齐节点插件基准）

| 文件 | 说明 |
|------|------|
| `ConditionClipModel.hpp` | 类型专属模型：琥珀棕 #8D6E63、定长、L 形角标（Jump 同款）、块面文字备注名优先（空=COND，不显示条件表达式） |
| `ConditionClipSection.hpp/.cpp` | 专属编辑区：switch…case…default 结构——状态地址行（可编辑下拉+当前值只读显示）+ 条件行列表（JS 表达式 → 目标下拉+时刻+删除）+ 添加条件 + default 兜底行；条件行全量重建范式（行容器必须 `rules_lay_->addWidget(...)`） |
| `PluginDefinition.hpp/.cpp` | 插件定义（CLIP_TYPE "Condition"，显示名「条件」，分类「控制」，无媒体绑定） |
| `CMakeLists.txt` | 独立 target（`plugin_condition` → `bin/plugins/TimeLine/condition.plugin`，另链 StatusContainer） |

## 加载（磁盘驱动，零内置兜底）

编译产物 `condition.plugin` 落 `bin/plugins/TimeLine/`，宿主 BasePluginLoader 磁盘扫描自动收录——删除插件文件后 Condition 类型不可建（与其他片段类型一致）。
