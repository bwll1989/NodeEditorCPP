# Artnet TimeCode Generator

向网络发送 SMPTE 时间码（ArtTimeCode，OpCode `0x9700`），供灯光台、
QLab / Resolume / 其他 Flow 实例等 Art-Net 时间码接收方跟随。

## 端口

| 端口 | 方向 | 类型 | 说明 |
|---|---|---|---|
| In 0 | START | Variable | bool，启动/停止发送 |
| In 1 | RESET | Variable | true 触发时间码归零并立即定位 |
| In 2 | SYNC | SyncData | 绑定同步源（Timeline/音频/MTC 等），跟随源位置发送 |
| Out 0 | TIMECODE | Variable | 当前发送的时间码字符串 |
| Out 1 | START | Variable | 当前运行状态 |

## 属性

- **targetHost**：目标地址（单播 IP 或子网广播，如 `192.168.0.255`）
- **offset**：时间码偏移（帧，可负）
- **syncOffset**：SYNC 秒 → 时间码的映射偏移（秒，可负）
- **timecodeType**：帧率类型——仅 Art-Net 支持的 4 种（Film 24 / PAL 25 / NTSC Drop 29.97 / NTSC 30）

## 发送策略

- 播放启动/跳转/停止时立即发一条定位包，随后按帧率每帧一包
- SYNC 跟随模式：按全局时钟外推源期望位置，帧差超 1 帧重新对齐（定位包+时钟重置）；
  源暂停时停发定格，恢复后自动重新锁定
- 未经 SYNC 绑定时为自由走带（QElapsedTimer 折算，长期不漂移）
- 实际发包由 ArtnetService 单例完成（全进程唯一 :6454 套接字，工作线程发送）

## 示例
![img.png](img.png)
