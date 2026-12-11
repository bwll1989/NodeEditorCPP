//
// Created by Flow 2026/12/08.
// Art-Net 时间码生成器（ArtTimeCode）——见头文件说明
//

#include "ArtnetTimeCodeSender.h"
#include "ArtnetService.h"
#include "Common/DataTypes/Sync/SyncChannelRegistry.h"
#include <QDebug>
#include <cmath>
#include "ArtnetService.h"

namespace {
constexpr int kTickIntervalMs = 5;  ///< 定时器粒度；发送数量按耗时折算，与精度无关
constexpr int kMaxFramesPerTick = 64; ///< 单次 tick 追赶上限，防止挂起后猛发
} // namespace

ArtnetTimeCodeSender::ArtnetTimeCodeSender(QObject *parent)
    : QObject(parent)
{
    _timer = new QTimer(this);
    _timer->setTimerType(Qt::PreciseTimer);
    _timer->setInterval(kTickIntervalMs);
    connect(_timer, &QTimer::timeout, this, &ArtnetTimeCodeSender::tick);
}

ArtnetTimeCodeSender::~ArtnetTimeCodeSender()
{
    _timer->stop();
}

void ArtnetTimeCodeSender::setTarget(const QString &host, quint16 port)
{
    if (!host.trimmed().isEmpty()) {
        _host = host;
    }
    if (port != 0) {
        _port = port;
    }
}

void ArtnetTimeCodeSender::setTimeCodeType(TimeCodeType type)
{
    if (_type == type) {
        return;
    }
    _type = type;
    _base.type = _type;
    _sentFrames = 0;
    _clock.restart();
    if (!_syncSource) {
        sendOne(_base);   // 类型切换即定位，便于接收端立即按新帧率解释
    }
}

void ArtnetTimeCodeSender::stop()
{
    // 停止定时器与走带（不释放任何资源，可 setPlaying 重新启动）；
    // 与 MtcSender::stop 的差异：Art-Net 无"端口"可关，状态统一回到 stopped
    _timer->stop();
    _playing = false;
    emit statusChanged(true, QStringLiteral("stopped"));
}

void ArtnetTimeCodeSender::setTimecode(const TimeCodeFrame &frame)
{
    _base = frame;
    _base.type = _type;
    _sentFrames = 0;
    _clock.restart();
}

void ArtnetTimeCodeSender::setSyncSource(std::shared_ptr<NodeDataTypes::SyncSharedState> src)
{
    const bool hadSource = (_syncSource != nullptr);
    _syncSource = std::move(src);
    // 状态切换：清 hold 标记并解绑 v2 通道（清静默基线，下拍 lazy 重解析；
    // 重置防旧源 seq 基线把新源首拍误判为失联）
    _syncHold = false;
    _reader.unbind();

    // 源被移除（SYNC 连接断开）：立即定格并停发，避免按旧时钟"幽灵自跑"
    if (!_syncSource && hadSource) {
        _playing = false;
        sendFullFrame();   // 定位到当前定格位置，便于下游对齐
    }

    if (_timer && _syncSource && !_timer->isActive()) {
        _timer->start(); // 同步模式下定时器常开用于轮询源状态
    }
}

void ArtnetTimeCodeSender::sendOne(const TimeCodeFrame &frame)
{
    // ArtnetService::sendTimeCode 线程安全（内部排队到工作线程发包），
    // 本类定时器在节点主线程，发包走队列信号，不阻塞 UI
    ArtnetService::getInstance()->sendTimeCode(frame, _host, _port);
    emit timeCodeFrameGenerated(frame);
}

void ArtnetTimeCodeSender::sendFullFrame()
{
    sendOne(_base);
}

void ArtnetTimeCodeSender::setPlaying(bool playing)
{
    if (_playing == playing) {
        return;
    }
    _playing = playing;

    if (playing) {
        _sentFrames = 0;
        _clock.restart();
        if (!_syncSource) {
            sendOne(_base);   // 先定位，再进入每帧一包的流（同步模式下由 followSync 负责定位）
        }
        _timer->start();
    } else {
        if (!_syncSource) {
            _timer->stop();   // 同步模式下定时器保持运行（轮询源状态）
        }
        sendOne(_base);       // 停止时发最终定位，便于下游对齐
    }
}

void ArtnetTimeCodeSender::tick()
{
    // SYNC 跟随模式：先根据源状态/位置校正播放与时间码
    if (_syncSource) {
        followSync();
    }

    if (!_playing) {
        return;
    }

    const int fps = timecode_frames_per_sec(_type);
    const qint64 elapsedMs = _clock.elapsed();
    const qint64 targetFrames = static_cast<qint64>(std::floor(elapsedMs * fps / 1000.0));

    // 追赶式：按耗时折算应发帧数，逐帧补发（挂起后恢复不漂移）
    int guard = 0;
    while (_sentFrames < targetFrames && guard++ < kMaxFramesPerTick) {
        const TimeCodeFrame t = timecode_frame_add(_base, static_cast<int>(_sentFrames));
        sendOne(t);
        ++_sentFrames;
    }
}

void ArtnetTimeCodeSender::followSync()
{
    // v2 lazy 解析：SYNC 连线早于源首写时桥未建通道，逐拍重试直至收敛
    if (!_reader.bound() && _syncSource) {
        if (auto ch = NodeDataTypes::syncv2::SyncChannelRegistry::instance()
                          .resolve(_syncSource.get())) {
            _reader.bind(std::move(ch));
        }
    }
    if (!_reader.bound()) {
        _syncHold = false;
        return;
    }
    NodeDataTypes::syncv2::SyncState snap;
    const bool alive = _reader.readLive(snap, NodeDataTypes::monoNowMs());
    // SyncData v2：源存活 && 播放中 && 未失联——
    // 失联（seq 静默 >160ms / active=false）与源暂停同走定格路径：
    // 时间码对齐到源最后定格位置并停发，不跟冻结快照幽灵外推
    const bool active = alive && snap.playing;

    if (!active) {
        if (!_syncHold) {
            // 首次进入定格：时间码对齐到源位置并停发
            double targetSec = NodeDataTypes::syncv2::SyncReader::expectedNowSec(snap)
                               + _syncOffsetSec;
            if (targetSec < 0.0) {
                targetSec = 0.0;
            }
            setTimecode(time_to_timecode_frame(targetSec, _type));
            sendFullFrame();
            _syncHold = true;
        }
        _playing = false;
        return;
    }
    _syncHold = false;
    _playing = true;

    // 外推期望位置 → 目标帧号，与当前已发帧号比较，超死区（1 帧）重新对齐
    const int fps = timecode_frames_per_sec(_type);
    double targetSec = NodeDataTypes::syncv2::SyncReader::expectedNowSec(snap)
                       + _syncOffsetSec;
    if (targetSec < 0.0) {
        targetSec = 0.0;
    }
    const qint64 targetFrames = static_cast<qint64>(std::floor(targetSec * fps + 0.5));
    const qint64 currentFrames = timecode_frame_to_frames(_base, _type) + _sentFrames;

    if (std::abs(targetFrames - currentFrames) > 1) {
        setTimecode(time_to_timecode_frame(targetSec, _type));
        sendFullFrame();
    }
}
