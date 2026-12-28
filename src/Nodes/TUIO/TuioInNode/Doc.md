# TUIO Source（TUIO In）

TUIO 1.1 触控/物件追踪流输入节点。监听 UDP 端口（默认 **3333**），解码 `/tuio/2Dcur`、`/tuio/2Dobj`、`/tuio/2Dblb` 三类 profile，按帧聚合输出。

底层使用官方 TUIO11_CPP 参考实现（LGPL-3.0，动态链接 `Tuio11.dll`）。

## 输出端口（VariableData）

| 端口 | 名称 | 载荷 |
|------|------|------|
| 0 | CURSORS | `QVariantList`：当前存活触点快照 `[{id, profile, x, y, vx, vy, m}]` |
| 1 | OBJECTS | `QVariantList`：fiducial 物件 `[{id, classId, x, y, angle, va, m, r}]` |
| 2 | EVENTS | `QVariantList`：本帧事件，顺序为 added → updated → removed，每项 `event` 字段为 `add`/`update`/`remove` |
| 3 | COUNT | `int`：当前触点数 |

坐标为 TUIO 原始归一化值（0..1，原点左下、y 向上）。

## 属性

- **Port**（默认 3333）：UDP 监听端口，可通过全局 OSC 地址 `/port` 外控
- **Flip Y**（默认关）：y → 1-y 翻转（同时镜像 vy/angle），供左上原点惯例的下游节点使用

## 语义

- 每个OSC bundle 输出一帧：`added`（本帧新触点）/ `updated` / `removed` + 全量快照
- **EVENTS 只携带"变化"**：add（新触点）/ update（位置或速度确实变了）/ remove（抬起）。静止不动的触点**不产生任何事件**——官方 TuioClient 对与上一帧完全相同的 `set cur` 消息（x/y/速度/加速度逐位相等）静默丢弃，不派发 update 回调（见 `TuioClient.cpp` 的 set 处理分支）。静止触点仍会出现在 CURSORS 快照里，所以"CURSORS 有数据但 EVENTS 空"是静止触点的预期行为
- **失联自愈**：追踪端断流 2 秒后自动清空全部触点并发出 `clear=true` 帧（TUIO 协议无断连通知）
- 支持任意 profile 集合（2Dcur/2Dobj/2Dblb/25D/3D 均转发为对应事件，坐标字段按 profile 填充）

## 测试

默认端口 3333。可用 TouchDesigner TUIO Out、TUIOSimulator、reacTIVision，或仓库自带的 TUIO11_CPP 工具链（`TuioAudit`/`SimpleSimulator`）发送测试流。

仓库自带回归工具：

- `python tools/tuio_test_sender.py`：TUIO 1.1 测试发射器（2Dcur + 2Dobj，60fps，支持 --seconds/--cursors/--port）
- `python tools/tuio_diag_modes.py --mode canon|mixed|shuffle`：协议顺序诊断（shuffle 模式是故意违反协议的对抗场景，用于验证 TuioClient 的 fseq 帧边界行为）
- `build/bin/TuioDump.exe <port>`：官方参考客户端，打印所有 TuioListener 回调（互操作对照）
- `build/bin/TuioProbe.exe <port> <seconds>`：无头探针，统计 frames/cursorPeak/objectPeak/clear/updatedTotal
- `build/bin/TuioServe.exe <port> <seconds>`：无头发射器，复现 TuioOutNode 的 TuioServer 调用序列（两个持续移动的触点，其一中途抬起），用于 Out→In 闭环

**协议顺序注意**：每个 bundle 内必须保证 **fseq 是最后一条消息**（官方 TuioClient 在收到 fseq 时派发本帧所有 add/update 事件，fseq 先于 set 到达会导致光标事件永不派发）。reacTIVision/TouchDesigner/官方模拟器均遵守此顺序。

## 构建产物

`build/bin/plugins/DataFlow/TuioInNode.node`，依赖 `build/bin/Tuio11.dll`。
