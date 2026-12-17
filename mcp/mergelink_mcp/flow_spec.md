# MergeLink 节点图（.flow / DataFlow）JSON 格式规范

本规范描述 MergeLink 工程文件中 `DataFlow` 字段的 JSON 结构。你（AI）生成或修改节点图时必须严格遵守。

## 顶层结构

完整 `.flow` 工程文件顶层字段（**你只需要生成/修改 `DataFlow` 字段，其余由工具自动保留**）：

```json
{
  "appVersion": "1.6.14",
  "DataFlow": {
    "scene": { "nodes": [...], "connections": [...], "groups": [...] }
  },
  "TimeLine": { "...": "时间轴数据，不要改" },
  "ScheduledTasks": { "...": "计划任务，不要改" }
}
```

⚠️ **scene 包装**：当前版本 MergeLink 的 `DataFlow` 字段内层有一个 `"scene"` 键
（`DataflowViewsManger::load` 只读 `scene`，找不到就返回空图）。
你不需要自己包 scene：`apply_graph` 接受裸的 `{nodes, connections, groups}` 并自动包装；
`get_current_graph` 返回的也是拆包后的内容。

`apply_graph` 工具接受的输入：`{"nodes": [...], "connections": [...], "groups": [...]}`
（也兼容传入完整工程或已带 scene 包装的对象）。

## nodes 数组——节点对象

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `id` | int | 是 | 节点唯一编号，工程内不得重复。建议用不与现有冲突的递增整数 |
| `type` | string | 是 | **节点注册名，必须与 `search_nodes`/`get_node_doc` 返回的规范名完全一致**（含大小写、空格、斜杠） |
| `position` | object | 建议 | `{"x": 数值, "y": 数值}`，画布坐标。新增节点时给出，避免全部叠在原点 |
| `input-count` | int | 是 | 当前输入端口数量（可编辑端口的节点按实际数量填写） |
| `output-count` | int | 是 | 当前输出端口数量 |
| `port-editable` | bool | 建议 | 端口数量是否可编辑（与节点文档"端口数可编辑"一致，一般保持原图中的值） |
| `remarks` | string | 建议 | 节点备注，显示在画布上。给它一个说明用途的中文名 |
| `internal-data` | object | 谨慎 | 节点内部序列化状态（脚本、文件路径、已配置参数）。**见下方"internal-data 规则"** |

⚠️ **端口数防错（重要）**：只有 `port-editable: true` 的节点（如求和、Audio Matrix 等通道数可调节点）
才允许自定义 `input-count`/`output-count`；其余节点的端口数是注册模型固有属性，**软件会忽略
JSON 中不匹配的端口数并采用节点默认值**。因此：
- 新建**普通节点**：`input-count`/`output-count` 可以省略（软件按节点默认端口数创建）
- 新建**可编辑端口节点**：从 `get_node_doc`/`search_nodes` 返回的 ports 表推数量；表格中形如
  "In 1 … In N" 的一行代表一条可变通道，按实际需要配几路就填几，不要按表格行数照抄

## connections 数组——连接对象

⚠️ **字段名陷阱**：目标节点的字段名是 `intNodeId`（Qt 历史拼写，意为 into-node-id），**不是** `inNodeId`！必须写 `intNodeId`，写 `inNodeId` 会被静默忽略导致连接丢失。

```json
{
  "outNodeId": 6,
  "outPortIndex": 0,
  "intNodeId": 5,
  "inPortIndex": 0
}
```

| 字段 | 说明 |
|------|------|
| `outNodeId` | 源节点 id |
| `outPortIndex` | 源节点输出端口索引，从 0 开始，必须 < 该节点 `output-count` |
| `intNodeId` | 目标节点 id（注意拼写：int，不是 in） |
| `inPortIndex` | 目标节点输入端口索引，从 0 开始，必须 < 该节点 `input-count` |

数据流向：`outNodeId → intNodeId`。

## internal-data 规则（最高优先级）

1. **新建节点**：`internal-data` 写空对象 `{}`，或者干脆省略。**绝不凭空构造**——每个节点的内部数据结构各不相同，捏造会导致节点加载异常。
2. **保留已有节点**：修改图时，原图中已有节点的 `internal-data` 必须**原样复制**到新 JSON 中（除非你明确要改它的某个已文档化配置）。`get_current_graph` 默认会剥离该字段——需要改已有节点的内部配置时，用 `full=true` 拿完整数据。
3. 不确定某节点有哪些可配参数时，先用 `get_node_doc` 查它的属性说明；属性值通常通过外部控制地址（OSC）或端口设置，而不是直接改 `internal-data`。

## 工作流程（搭图/改图标准步骤）

1. `get_app_info` — 确认 MergeLink 在线。
2. `get_current_graph` — 拿当前图（精简，无 internal-data）。无工程时告知用户先在 MergeLink 里保存一个空工程，或直接从空图开始（工具会用最小模板打底）。
3. `search_nodes(关键词)` / `get_node_doc(类型名)` — 查节点能力、端口、属性、端口数可编辑范围。**不确定节点名时必须先查**；匹配方法见下节「节点匹配与搜索策略」。
4. 在当前图基础上做**增量修改**：保留不变的节点与连接，只增/删/改需要的部分。禁止推倒重画。
5. 生成新的 `DataFlow` JSON → 调 `apply_graph`。工具会做校验（type 存在性、id 重复、连接索引越界、别名归一化）并自动备份。
6. 应用成功后图已在 MergeLink 中加载。如需运行时调参数，用 `send_command`（根层节点地址形如 `/dataflow/{节点ID}/{参数}`，如 `/dataflow/3/offset`；嵌套在 Container 内才带容器路径段）。

## 节点匹配与搜索策略（找节点前必读）

用户口述的名字（产品名/设备名/功能描述）**经常不是节点注册名**。匹配节点必须
「名称 + 说明 + 端口/属性」三路印证，**禁止把用户说的名字直接当 type 用**：

1. **从用户描述提取多个候选关键词**，逐个 `search_nodes` 试搜，直到锁定节点。
   搜索是全文匹配（注册名/别名/分类/摘要/端口/属性），候选词包括：
   - 品牌与产品名（如 MergePlayer、SPlay、Artnet、OSC、PJLink）
   - 功能动作词（如 播放、切换、混音、检测、转发）
   - 被控对象词（如 时间轴、时间码、灯具、投影）
2. **读摘要确认语义**：搜索结果按相关度排序，逐条读 `summary` 判断是否是用户要的功能——
   注册名对但功能不符的不要选，摘要吻合但名字陌生的不要漏。
   **典型例子**：用户说「MergePlayer 控制节点」，实际注册名是 **Display Controller**
   （其摘要描述"通过 MergePlayer 的 standalone HTTP 控制面控制时间轴播放"）。
   按「MergePlayer」「播放控制」搜都应命中它，而库里**没有**叫 "MergePlayer" 的节点；
   因为找不到名字相似就断言不存在、或自造 "MergePlayer Controller" 这样的 type 都是错的。
3. **别名归一化**：`get_node_doc` 支持别名归一化（"AudioOut"→"Audio Out"；
   人工别名如 "MergePlayer"→"Display Controller"），拿不准时用 `get_node_doc` 校验，
   未知类型会返回近似建议。
4. **确认后再建**：`graph_add_node` 的 `node_type` 必须用 `search_nodes`/`get_node_doc`
   返回的 `type` 原文（含大小写、空格）。搜不到就换词或问用户，不要凭空造 type。

## 动态端口节点与连线核对（防崩溃，必读）

有一类节点的端口数**不随工程加载立即就绪**，而是运行中随数据异步展开：

- **FT-DAWController**：通道数 = DAW 播放列表展开结果（普通播放器 1 通道、点播播放器 8 通道），
  节点创建后以 0 端口存在，等 HTTP 轮询返回（约 2 秒）才扩展；
- **Delay**：输出口数量由延迟规则行数（`values.messages`）决定；
- 其他「端口按数据/列表动态增删」的模型同理（文档"端口说明"表标明数量随运行变化的均属此类）。

**从零新建这类节点后立即连线，是导致 MergeLink 崩溃的已实测事故源**：从零新建时节点
JSON 端口数为 0，此时引用其端口索引创建连线会触发崩溃（2026-12-16 两次实测复现）。
**已保存的 flow 重新打开是安全的**：保存时已展开的端口数（如 FT-DAWController 的 34/34）
已持久化进 JSON，重开加载即就绪，可正常连线。
因此连线前必须执行「端口可编辑性判断 + 实时端口数核对」：

1. **先分类节点端口**：
   - *固定端口节点*（绝大多数）：端口数 = 注册模型固有属性，创建后立即可连；
   - *可编辑端口节点*（求和、Audio Matrix 等）：JSON 端口数加载即生效，可直接按目标数量连线；
   - *动态端口节点*（如 FT-DAWController）：**从零新建**时端口数为 0（JSON 未携带
     input-count/output-count），等运行时数据展开；**保存的工程**已把展开后的端口数持久化，
     重新加载端口即就绪、可直接连线——这是与从零新建的本质区别。
2. **从零新建的动态端口节点禁止与建节点同轮连线**：第一轮只 `graph_add_node` / apply 建节点并配好
   internal-data（如 FT-DAWController 的 `values.host`）；
3. **确认端口就绪后再连线**：用 `graph_state` 轮询该节点，等 `input_count`/`output_count` 大于 0
   （= 播放列表已加载），再发起连线；连线时端口索引必须小于运行时实际端口数
   （已保存工程重开时端口已就绪，可直接连线）；
4. **通道语义先核实**：动态通道顺序由上游数据决定（FT-DAWController 按 `players[].sort` 升序展开，
   点播播放器占 8 通道），连线前先读数据源（如 `GET /api/daily/playlist`）确认通道号与播放器的对应关系，
   不要想当然按"第 N 个播放器 = 端口 N-1"。

典型事故记录（2026-12-16）：FT-DAWController（host=10.65.37.116）从零新建（0 端口）后
同轮把 Condition/Delay 连到其端口 0/1 并 apply_graph → 加载返回成功、数秒后进程崩溃。
正确做法：先建节点（3 条固定端口连接），等 graph_state 显示 DAW 端口已展开，再补 2 条通道连接，
最后保存——保存后的工程端口数已持久化，重开不崩。

## 端口与连接注意事项

- 每个节点的默认端口数、是否可编辑、最小/最大数量、末端口差异，查 `get_node_doc`。
- 可编辑端口的节点（如求和、选择器）：增加输入时同步修改 `input-count`，新增端口的类型见文档"新增端口类型"列。
- **末端口差异**：部分节点最后一个端口的类型/语义与前面的通用端口不同（文档"末端口差异"列有说明），连线前务必确认。
- 端口类型要匹配（VariableData 通用变量 / AudioData 音频 / ImageData 图像 / GpuTexture 纹理）；类型不匹配的连接可能被 MergeLink 拒绝或产生无数据输出。
- **动态端口节点**（FT-DAWController / Delay 等端口数随运行时数据变化的节点）：**从零新建**时端口数为 0，
  必须按上一节流程"先建节点 → graph_state 确认端口展开 → 再连线"；**已保存的 flow 重新打开不受此限**
  ——持久化的端口数加载即生效，可直接连线。
