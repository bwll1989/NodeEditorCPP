//
// Created by Flow 2026/12/08.
// Art-Net 时间码生成器：复刻 MtcSender 的 SYNC 跟随范式，把传输层从 MIDI 换成
// ArtTimeCode（OpTimeCode 0x9700，经 ArtnetService 单例发送）。
//
// 与 MtcSender 的差异：
//  - 无 Quarter-Frame 概念：ArtTimeCode 单包携带完整时间码，每帧一包即可；
//    播放启动/跳转/停止时立即发一条定位包（对应 MTC 的 Full-Frame）
//  - 无设备概念：目标为 IP 地址（广播或单播）
//  - 定时策略与 MtcSender 一致：QElapsedTimer 累计耗时折算应发帧数（追赶式），
//    5ms 定时粒度只影响追赶批量，不影响精度；SYNC 模式 1 帧死区重对齐
//

#pragma once

#include <QObject>
#include <QTimer>
#include <QElapsedTimer>
#include <memory>

#include "Common/AppConfig/TimeCodeDefines.h"
#include "Common/DataTypes/SyncData.h"
#include "Common/DataTypes/Sync/SyncReader.h"   // SyncData v2 轻量读侧（主从型发生器消费原语）

#if defined(ARTNETSERVICE_LIBRARY)
#define ARTNETSERVICE_EXPORT Q_DECL_EXPORT
#else
#define ARTNETSERVICE_EXPORT Q_DECL_IMPORT
#endif

/**
 * @brief Art-Net 时间码生成器：把 SYNC 源位置（或自由走带时钟）按帧率编码为
 *        TimeCodeFrame，经 ArtnetService 发送 ArtTimeCode 包
 *
 * - 播放启动/跳转/停止时立即发一条定位包，再进入每帧一包的稳态流
 * - 定时基于 QElapsedTimer 累计耗时折算应发送的帧序号（追赶式），
 *   不依赖 Windows 定时器精度，长期走带不漂移
 */
class ARTNETSERVICE_EXPORT ArtnetTimeCodeSender : public QObject {
    Q_OBJECT

public:
    explicit ArtnetTimeCodeSender(QObject *parent = nullptr);
    ~ArtnetTimeCodeSender() override;

    /** @brief 当前是否正在发送时间码流 */
    bool isPlaying() const { return _playing; }

    /** @brief 当前目标地址 */
    QString targetHost() const { return _host; }

public slots:
    /** @brief 设置目标地址与端口（播放中切换立即生效，下一包发往新地址） */
    void setTarget(const QString &host, quint16 port);

    /** @brief 设置帧率类型（切换后重置内部走带时钟） */
    void setTimeCodeType(TimeCodeType type);

    /** @brief 停止发送（保留配置，可再次 setPlaying 继续） */
    void stop();

    /** @brief 设置起始时间码（播放中调用会立即发定位包并重新对齐节拍） */
    void setTimecode(const TimeCodeFrame &frame);

    /** @brief 播放/暂停。true：发定位包后开始按帧率发流；false：停发并发最终定位包 */
    void setPlaying(bool playing);

    /** @brief 立即发送一条定位包（不改变播放状态） */
    void sendFullFrame();

    /**
     * @brief 绑定同步源（SYNC→Art-Net TimeCode 跟随模式，范式与 MtcSender 一致）
     * tick 每轮读源快照：源播放中按全局时钟外推期望位置，
     * 帧差超过死区（1帧）时重新对齐（定位包 + 走带时钟重置）；
     * 源暂停/失效时停发并定格；未绑定则保持自由生成行为。
     */
    void setSyncSource(std::shared_ptr<NodeDataTypes::SyncSharedState> src);

    /** @brief 设置 SYNC 秒 → 时间码的映射偏移（秒，可负） */
    void setSyncOffsetSec(double sec) { _syncOffsetSec = sec; }

signals:
    /** @brief 每发送 1 帧发一次，供 UI 显示（显示当前已发出的帧号） */
    void timeCodeFrameGenerated(TimeCodeFrame frame);

    /** @brief 状态变化（error=true 显示为红色；如 ready/stopped） */
    void statusChanged(bool error, QString message);

private slots:
    void tick();

private:
    void sendOne(const TimeCodeFrame &frame);
    void followSync();

    QTimer *_timer {nullptr};
    TimeCodeFrame _base {0, 0, 0, 0, TimeCodeType::PAL}; ///< 走带起始时间码
    TimeCodeType _type {TimeCodeType::PAL};
    qint64 _sentFrames {0};          ///< 本段走带已发送的帧数（相对 _base）
    bool _playing {false};
    QString _host {QStringLiteral("192.168.0.255")};
    quint16 _port {6454};
    QElapsedTimer _clock;

    // ---- SYNC→Art-Net TC 跟随（SyncData v2 体系，范式与 MtcSender 一致）----
    std::shared_ptr<NodeDataTypes::SyncSharedState> _syncSource; ///< SYNC 输入句柄（v2 通道 resolve 键；未绑定=自由生成）
    double _syncOffsetSec {0.0};     ///< SYNC 秒 → 时间码偏移
    bool _syncHold {false};          ///< 源暂停/失效：停发、定格
    /// v2 轻量读侧（SyncReader.h）：tick 侧直读 v2 通道判活+外推，
    /// 通道经 SyncChannelRegistry 指针键控 lazy resolve（落空下拍重试）
    NodeDataTypes::syncv2::SyncReader _reader;
};
