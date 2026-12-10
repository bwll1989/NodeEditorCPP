//
// Created by WuBin on 2026/12/10.
// SyncV1Bridge 实现：v1 状态写 → 沿推断 → v2 快照 + 命令（协议序保序）。
//
#include "SyncV1Bridge.h"

namespace NodeDataTypes {
namespace syncv2 {

SyncV1Bridge::SyncV1Bridge(QString sourceId)
    : m_sourceId(std::move(sourceId))
    , m_channel(SyncChannelRegistry::instance().ensure(m_sourceId))
{
}

void SyncV1Bridge::publish(double positionSec, qint64 anchorFrameCount, bool playing)
{
    if (!m_channel) {
        m_channel = SyncChannelRegistry::instance().ensure(m_sourceId);
        if (!m_channel) return;
    }

    // ---- 沿推断（与 v1 write 的沿检测同口径，转 v2 命令语义）----
    std::optional<SyncCommand> preLocate;   // S2：恢复位≠停止位时先发
    std::optional<SyncCommand> command;
    if (playing && !m_lastPlaying) {
        // 播放沿：恢复点=当前播放头位置；S2 恢复位≠停止位 → 先 Locate 再 Play
        if (m_hadBasis && positionSec != m_lastStopSec) {
            SyncCommand locate;
            locate.kind        = SyncCommand::Kind::Locate;
            locate.positionSec = positionSec;
            preLocate = locate;
        }
        SyncCommand play;
        play.kind        = SyncCommand::Kind::Play;
        play.positionSec = positionSec;
        command          = play;
    } else if (!playing && m_lastPlaying) {
        // 停止沿：Stop{权威定格位}
        SyncCommand stop;
        stop.kind        = SyncCommand::Kind::Stop;
        stop.positionSec = positionSec;
        command          = stop;
        m_lastStopSec    = positionSec;
    } else if (!playing && m_hadBasis && positionSec != m_lastPositionSec) {
        // 定格期间位置变化（拖动/归零/重锚）：Locate（S1 唯一合法来源）
        SyncCommand locate;
        locate.kind        = SyncCommand::Kind::Locate;
        locate.positionSec = positionSec;
        command            = locate;
        m_lastStopSec      = positionSec;
    }

    // ---- v2 写入：先快照（时钟指针），后命令（协议序：状态先、命令后）----
    SyncState st;
    st.positionSec      = positionSec;
    st.anchorFrameCount = anchorFrameCount;
    st.playing          = playing;
    st.active           = true;
    st.env.steadyNs     = std::chrono::steady_clock::now()
                             .time_since_epoch().count();
    st.env.provenance   = m_sourceId;
    m_channel->write(st);                   // 时钟指针（外推用，非走带指令）

    if (preLocate) {
        m_channel->emitCommand(*preLocate); // S2：先 Locate 再 Play
    }
    if (command) {
        m_channel->emitCommand(*command);
    }

    // ---- 推进内部基准（下次推断的比较基线）----
    m_lastPositionSec = positionSec;
    m_lastPlaying     = playing;
    m_hadBasis        = true;
}

} // namespace syncv2
} // namespace NodeDataTypes
