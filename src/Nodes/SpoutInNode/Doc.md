# Spout In

## 1. 节点说明

> ⚠️ **版本要求**：本节点为 **Advance（进阶版）** 功能，需有效授权后才能加载使用。

从本机 Spout 发送端接收实时画面，并输出为图像流。适用于与 Resolume、TouchDesigner 等软件互通。

## 2. 端口说明

| 方向 | 默认数量 | 可编辑 | 最小 | 最大 | 新增端口类型 | 末端口差异 |
|------|----------|--------|------|------|--------------|------------|
| 输入 | 2 | 否 | 2 | 2 | — | 无 |
| 输出 | 1 | 否 | 1 | 1 | — | 无 |

> 本表对应 .flow 中该节点的 `input-count` / `output-count` / `port-editable` 三个字段：
> AI 搭图时连接索引不能超过当前端口数，可编辑节点的取值范围由"最小/最大"给出。



### 输入

- **端口 0**（VariableData）：发送端名称（字符串），可远程指定源。
- **端口 1**（VariableData）：启用/停止接收（布尔）。

### 输出

- **输出 0**（ImageData）：当前 Spout 帧。

## 3. 界面与属性

节点控件面板（`WidgetEmbeddable=false`，显示在右侧属性面板，不嵌入节点体）包含：

| 控件 | 说明 |
|------|------|
| 发送端下拉列表 | 列出本机所有 Spout 发送端，选择即切换源 |
| 开始/停止按钮 | 开启或停止接收，_checked 状态与 `enable` 属性双向同步 |
| 连接状态指示 | 显示当前是否正在接收 |

节点公开 2 个 `Q_PROPERTY`：

| 属性 | 类型 | 说明 |
|------|------|------|
| `source` | QString | 当前 Spout 发送端名称 |
| `enable` | bool | 是否正在接收（读写即启停） |

## 4. 外部控制（OSC 地址）

地址前缀：`/dataflow/{别名}/{节点ID}/…`

| 地址 | 方向 | 说明 |
|------|------|------|
| `/source` | 可写（命令） | 字符串，切换 Spout 发送端；运行中改名会同步转发给接收线程 |
| `/enable` | 可写（命令） | 布尔，`true` 开始接收、`false` 停止接收；与开始/停止按钮状态联动 |

两个属性均通过 `registerExternalBinding` 注册并订阅 Command 事件，外部写入实时生效。

## 5. 行为细节

- **端口语义**：输入 0 收到字符串即调用 `setSource`（切换发送端，同时同步线程目标名与下拉框，不自动启停）；输入 1 收到布尔即调用 `setEnable`（`true` 启动接收线程，`false` 停止）。
- **接收线程**：独立 `SpoutReceiverWorker`（QThread）按发送端名称连接；工作线程上下文**格式对齐共享组锚 + 显式 `setShareContext(globalShareContext)`**（与 SpoutOut 同款，防 wglShareLists 静默失败黑帧）；运行中切换 `source` 会将新名称转发给线程，无需重启。
- **GPU 纹理直通（默认）**：持久 scratch 纹理承接 `ReceiveTexture` 拷贝，确认新帧后 blit 到独立 RAII 输出纹理发布，**全程无 CPU 像素路径**（与 SpoutOut 的 SendTexture 对称）。scratch/输出分离：输出纹理一经发布即被跨线程消费不可覆写，且无新帧轮询拍零纹理分配、Spout 静默拷贝失败（共享纹理互斥锁超时）时 blit 出上一帧合法内容自愈不闪黑。`bInvert=false`（Out 端原样发出，共享 DX 纹理自顶向下），与 CPU 路径同向；`IsUpdated()` 跳过连接/换源/重建 interop 拍（该拍 Spout 未拷贝，直接发即垃圾帧）；发布前 `glFinish` 保证跨线程/跨上下文可见性；GPU 连续失败 30 次熔断本会话转 CPU（防两路径方向不一致混发翻跳）。注意 Spout 的 ReceiveTexture 内部失败也恒返回 true，须以 `glGetError` 为准。
- **CPU 兜底路径**：`ReceiveImage` BGRA 直出（不再转 BGR），下游 `ImageFrame::fromBgra8Mat` 快路径上传（跳过色彩转换）；仅在强制开关或 GPU 熔断后逐帧执行，环境变量 `FLOW_SPOUTIN_FORCE_CPU=1` 强制走此路径（诊断对照用）。
- **帧管线（与 NDI In 同模式）**：接收线程回调将新帧写入挂起槽（pending 合并、只留最新；GPU 帧存 RAII 句柄、CPU 帧存裸 BGRA Mat），调度到 GUI 线程后一次性完成纹理获取/上传并按时间戳去重推入输出环形缓冲，避免重复帧。
- **停止清理**：`stopReceiving` 停线程后释放挂起帧、清空输出缓冲并重置时间戳；关闭状态指示。析构 `wait(3000)` 带超时，防 Spout 调用卡死拖挂关闭。
- **持久化**：`save()` 使用**顶层键** `currentSender`（发送端名）、`isReceiving`（是否接收），无 `values` 包裹、也不调用基类 save；`load()` 恢复发送端名后，若 `isReceiving=true` 则延迟 **1000 ms** 自动调用 `setEnable(true)` 重新开始接收（等待界面初始化完成）。

## 6. 使用说明与典型接法

1. 确保发送端软件已开启 Spout 输出。
2. 在节点中选择发送端并点击开始。
3. 将图像输出接到处理链或 Spout/NDI 转发节点。

## 7. 示例

TouchDesigner Spout Out → Spout In → 特效链 → Spout Out → 投影软件。

