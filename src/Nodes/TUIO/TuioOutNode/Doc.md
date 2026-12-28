# TUIO Output（TUIO Out）

TUIO 1.1 触点流输出节点。把上游数据发布为标准 `/tuio/2Dcur` UDP 流（默认发往 **127.0.0.1:3333**）。

底层使用官方 TUIO11_CPP 的 `TuioServer`（LGPL-3.0，动态链接 `Tuio11.dll`），alive/set/fseq 帧序、session id 分配与事件语义全部由官方实现保证。

## 输入端口（VariableData）

| 端口 | 名称 | 载荷 |
|------|------|------|
| 0 | CURSORS | `QVariantList`（或单个 `QVariantMap`）：`[{id?, x, y}, ...]` |

- `x`/`y` 为归一化 0..1 坐标；缺 `x`/`y` 的项跳过
- `id` 缺省时按列表下标作为会话键
- **每次收到输入即发出一个 TUIO 帧**：与上一帧 diff——新会话 add、坐标变化 update、消失的会话 remove；坐标无变化不发包动作（空帧仍会 commit，保持 fseq 前进）
- 上游断开连接视为空列表：全部触点抬起

坐标约定：TUIO 原点在左下、y 向上。若上游给的是左上原点（屏幕/画布惯例）坐标，勾选 **Flip Y**（y → 1-y）。

## 属性

- **Host**（默认 127.0.0.1）：目标主机
- **Port**（默认 3333）：目标 UDP 端口
- **Flip Y**（默认关）：发送前 y → 1-y

## 典型用法

`TuioIn → TuioOut` 转发/转端口；或任意节点输出 `[{x, y}]` 列表驱动外部 TUIO 消费端（TouchDesigner TUIO In、Unity TuioManager 等）。

## 测试

`build/bin/TuioProbe.exe <port> <seconds>` 或 `build/bin/TuioDump.exe <port>` 可直接观察本节点发出的流；也可以把本节点发往 3333、用 TuioIn 节点（监听 3333）自环验证。

## 构建产物

`build/bin/plugins/DataFlow/TuioOutNode.node`，依赖 `build/bin/Tuio11.dll`。
