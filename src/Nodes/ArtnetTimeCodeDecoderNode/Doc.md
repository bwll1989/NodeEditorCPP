# Artnet TimeCode Decoder

接收网络上其他设备（灯光台、QLab、Resolume 等）广播的 **ArtTimeCode**（Art-Net OpCode `0x9700`）SMPTE 时间码，解码后发布为节点图时钟源。

## 端口

| 方向 | 端口 | 类型 | 说明 |
|---|---|---|---|
| Out 0 | FRAMES | Variable | 帧号 |
| Out 1 | SECONDS | Variable | 秒 |
| Out 2 | MINUTES | Variable | 分 |
| Out 3 | HOURS | Variable | 时 |
| Out 4 | TOTAL | Variable | 时间码折算总帧数 |
| Out 5 | SYNC | SyncData | 时钟源（TC 含偏移映射为内部秒，可驱动 AudioDecoder 等从机） |

## 属性

- **offset**：时间码偏移（帧，可负），作用于全部输出口与 SYNC。

## 协议要点

- 时间码与 Universe 无关，全网广播语义；节点不绑定端口，收到即用。
- 帧率类型来自包内 Type 字节（0=Film 24fps / 1=EBU 25fps / 2=DF 29.97fps / 3=SMPTE 30fps），面板状态行实时显示识别结果与来源 IP。
- 超过 500ms 无新帧，SYNC 输出置无效（跟随端保持定格；时间码恢复后自动重新锁定）。
- 依赖 ArtnetService（全进程唯一 :6454 套接字），无独立网络配置。

## 示例
![img.png](img.png)