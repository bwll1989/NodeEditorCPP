# Condition 条件跳转片段（src/Clips/Condition/）

- **定位**：只在时间轴中存在——无媒体文件、无画布呈现（`asset_id` 恒空）；播放头到达（上升沿，与 Jump 同款 250ms 步长护栏 fail-open）时按 **StatusContainer 当前值**对规则表**自上而下逐条求值**（ValueLookup「首条命中」范式）——首条成立的规则跳其目标，全部不成立走「未命中」默认分支，各自可选 marker / 回到起点 / 不跳转（直行）。
- **条件源**：`StatusContainer`（外部控制统一状态池——OSC/UDP、HTTP `POST /api/command`、WebSocket 8992、界面控件、曲线片段发送等一切写入均进容器）。地址下拉现取 `instance()->addresses()`，手输新地址直接可用。
- **规则求值**（每条 = 地址 + 运算符 + 比较值，保守默认）：
  - 地址从未写入 → 该条不成立（继续判下一条）；`exists` 运算判 `contains(address)`；
  - `>/>=/</<=` 仅数值（`QVariant→double`：bool→1/0，数字串可转；任一侧不可数值化 = 不成立）；
  - `==/!=` **数值优先**——两侧均可数值化走精确双精度比较，任一侧非数值回退文本比较（忽略大小写）；
  - `contains/notcontains/startsWith/endsWith` 文本比较（忽略大小写）——**条件支持文本**；
  - 未知运算符（旧存档/手改 JSON）保守不成立。
- **配置存储** `ms::Clip.clip_data`（pb field 13，零 proto 变更零安卓同步）：
  `{"rules":[{"address":"/x/y","op":"==","value":"5","targetUs":us,"targetName":"…"}, …],"defaultUs":us,"defaultName":"…"}`
  —— 规则表自上而下首条命中者生效；`targetUs/defaultUs < 0` = 该分支不跳转；`value` 统一存文本（数值/文本条件同域）；`targetName/defaultName` 为 marker 活引用键（拖拽移位后执行按名现查跟随现值，Us 快照仅引用失效兜底）。
  兼容：旧单条件扁平域（`statusAddress/op/value/metUs/missName…`）面板与执行链双端读入即迁移（`value` 原 double 转文本；`missUs/missName` → 默认分支），写回即新域。
- **执行链**：宿主适配器播放头推进链上升沿 → `fireConditionCommand`（规则表逐条求值 + 命中/默认分支选择 + marker 活引用现查）→ `GlobalEventBus /timeline/master/gate` `{mode:"jump", targetUs}` → 控制器 `handleSeekTo`（与 Jump/手动拖播放头同一入口，会话广播 + 音频重锚 + 预览 + 调度线程 poke）。
- **分支哨兵**：`targetUs < 0` = 不跳转（继续播放）——新建片段默认（空规则 + 未命中不跳），防误拖即跳起点。

## 文件结构（对齐节点插件基准）

| 文件 | 说明 |
|------|------|
| `ConditionClipModel.hpp` | 类型专属模型：琥珀棕 #8D6E63、定长、L 形角标（Jump 同款）、块面文字备注名优先（空=COND，不显示条件表达式） |
| `ConditionClipSection.hpp/.cpp` | 专属编辑区：规则卡片列表（地址可编辑下拉+当前值只读显示 / 运算符+数值或文本 / 成立目标下拉+时刻）+ 添加/删除 + 未命中默认分支；卡片全量重建范式 |
| `PluginDefinition.hpp/.cpp` | 插件定义（CLIP_TYPE "Condition"，显示名「条件」，分类「控制」，无媒体绑定） |
| `CMakeLists.txt` | 独立 target（`plugin_condition` → `bin/plugins/TimeLine/condition.plugin`，另链 StatusContainer） |

## 加载（磁盘驱动，零内置兜底）

编译产物 `condition.plugin` 落 `bin/plugins/TimeLine/`，宿主 BasePluginLoader 磁盘扫描自动收录——删除插件文件后 Condition 类型不可建（与其他片段类型一致）。
