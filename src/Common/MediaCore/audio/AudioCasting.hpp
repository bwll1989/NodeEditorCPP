// ============================================================================
//  AudioCasting.hpp —— 音源选配（编辑器预览拍与 display 渲染拍的共用出口）
//
//  设计依据（2026-11-10 收口）：两端此前各持一份 ~40 行同构的"活跃片段
//  筛选 → 音源池化 → AudioVoice 组装"逻辑——语义漂移温床（A/V 同步的
//  锚点逻辑必须单源），收敛为本头单一实现。
//
//  选源规则（2026-11-11 用户定案：无音轨 = 无声）：
//    * 真实素材音频优先（AudioMediaSource，池化跨拍复用——解码器开启/
//      线程启动是重操作，每片段仅构建一次）；
//    * 素材无音轨/打开失败（文件未到达）→ 不建 voice（无声）；文件落盘
//      后下拍自动接管（与视频"prepare 每帧重试"自愈语义同源）；
//    * MS_AUDIO_SINE=1 强制正弦（输出链路诊断用，频率 = 220 + hash%661）。
//    【退役记录】原"无音轨 → 正弦测试音回退"是 2026-11-10 音频验证期
//    的临时设计——真实使用中被用户判为缺陷（无音轨素材响测试音）。
//
//  【池条目指纹铁律】池键 = clip id，但源内容取决于素材路径——片段换绑
//  素材（同 clip id 指向新 asset）时旧源不得命中：条目（AudioPoolEntry，
//  定义在 AudioTypes.hpp）记录构建时的素材路径，不匹配即重建（否则
//  声音错素材）。
// ============================================================================

#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "audio/AudioTypes.hpp"       // IAudioSource/AudioPoolEntry
#include "audio/AudioEngine.hpp"      // AudioVoice（本头 signature 消费；
                                       // 此前靠调用方先 include——主程序
                                       // TU 先 include 本头即 C2955，2026-11-13 补自足）
#include "audio/AudioMediaSource.hpp"
#include "audio/SineAudioSource.hpp"
#include "engine/TimelineEngine.hpp" // isActive（与视频取帧同一活跃判定）
#include "engine/TweenEngine.hpp"    // resolveGain（增益解算一个出口）
#include "model/SceneModel.hpp"      // Scene/Clip/Asset

namespace ms::audio {

// 池超限兜底阈值：异常场景（clip id 爆量）下丢弃重建，防无界增长
inline constexpr std::size_t kAudioPoolLimit = 64;

// 【失败冷却负缓存（2026-12-01，115 取证实锤的风暴修复）】-----------------
// 无音轨素材 opened()=false 不入池 → 下一拍重构造 AudioMediaSource（每拍
// avformat_open_input + demux 扫描 + PcmRing/解码线程 spawn）——display 每
// 渲染拍重开文件一次，115 现场实测 ~60 次/s 的 open 风暴（无音轨 90fps
// HAP 素材；ffmpeg 容器头解析风暴与 S-合成异常 no_frame=1 同步出现）。
// 修复：按路径记"上次 open 失败的墙钟"，冷却期内直接无声跳过，不重开。
// 自愈语义保留：冷却到期重试一次，文件落盘/修复后最迟 kAudioOpenCooldownMs
// 内自动接管（对比修复前的"下一拍立即接管"，仅慢一个冷却窗，可接受）。
// 【线程模型】调用方每进程单线程：编辑器 TimelineAudioBusHost（单拍一次
// track_index=-1）与 display RenderThread::audioTick（渲染线程）各自独占
// ——static map 无竞争；两端进程隔离，各自独立冷却。
inline constexpr std::int64_t kAudioOpenCooldownMs = 2000;
inline std::map<std::string, std::int64_t>& audioOpenCooldown() {
    static std::map<std::string, std::int64_t> s_open_cooldown; // path → 可重试 steady ms
    return s_open_cooldown;
}

// ---------------------------------------------------------------------------
// buildVoices：收集活跃音频片段 → 池化选源 → 组装混音输入清单。
//   \param t_us     播放头（会话时间；非 Playing 时调用方直接清空 out）
//   \param assets_root 素材根目录（透传 AudioMediaSource）
//   \param pool     跨拍音源池（clip id → 条目；调用方持有）
//   \param out      本拍混音输入（调用方复用缓冲；先清空）
//   \param track_index 轨道过滤（-1 = 全部轨道；>=0 = 只取该轨道的片段）。
//   【按轨道分 bus（2026-11-13 用户定案）】TimelineAudioBusHost 每轨一个
//   混音引擎（轨道 N → BUS N+1），同一选源规则按轨道切片——选源语义仍
//   本函数单一出口，不另持副本（防两端口径漂移）。
// 【池清空铁律】池超限清空必须在取声源指针之前——unique_ptr 清空会使
// 早先 voices 里的裸指针悬垂（本拍内只允许一次、且在循环外）。
//
// 【无音轨 = 无声（2026-11-11 用户定案）】素材无音轨/打开失败（文件未
//   到达/坏文件）→ 不建 voice（片段无声），正弦测试音回退退役——用户
//   明确"素材无音频时应该是无音频输出"，测试音在真实使用中是噪音。
//   自愈语义与视频一致：文件落盘后下一拍打开成功入池，声音自动出现。
//   MS_AUDIO_SINE=1 诊断开关保留（强制全部正弦，输出链路验证用）。
// ---------------------------------------------------------------------------
inline void buildVoices(const Scene& scene, std::int64_t t_us,
                        const std::string& assets_root,
                        std::map<std::string, AudioPoolEntry>& pool,
                        std::vector<AudioVoice>& out,
                        int track_index = -1) {
    if (pool.size() > kAudioPoolLimit) pool.clear();
    out.clear();
    static const bool kForceSine = [] {
        const char* e = std::getenv("MS_AUDIO_SINE");
        return e && std::string_view(e) == "1";
    }();
    // ---- 轨道整轨屏蔽 mute/solo（2026-11-25）-------------------------------
    // 【整轨语义·用户定案】任一轨 solo → 仅 solo 轨参与（音视频灯光控制
    // 全部保留，solo 优先于 mute）；无 solo → mute 轨整体屏蔽。本处只承担
    // 音频选源；画面走 TimelineEngine::evaluate、灯光控制走发送快照/触发，
    // 全部消费点共用 SceneModel.hpp 的 anySoloTrack/trackFiltered 单源判定。
    // 编辑器预览（TimelineAudioBusHost）与 display 渲染拍（RenderThread）
    // 共用本出口——一处判定两端生效，无副本无漂移。
    const bool any_solo = anySoloTrack(scene.timeline);
    int track_idx = 0;
    for (const auto& track : scene.timeline.tracks) {
        const bool track_filtered = trackFiltered(any_solo, track);
        const bool track_selected =
            (track_index < 0 || track_idx == track_index) && !track_filtered;
        ++track_idx;
        if (!track_selected) continue;
        for (const auto& c : track.clips) {
            if (!TimelineEngine::isActive(c, t_us)) continue;
            // 素材路径指纹（空 = 未绑定素材/强制正弦诊断）——池命中还须
            // 路径一致（换绑素材旧源不得命中）
            std::string asset_path;
            if (!kForceSine) {
                const Asset* a = scene.findAsset(c.asset_id);
                if (a && !a->path.empty()) {
                    asset_path = a->path;
                } else if (!a && !c.asset_id.empty()) {
                    // 【无声定位器 2026-11-13】clip 活跃但引用素材在场景
                    // 素材表里不存在——"视频有画面（transform.w 兜底）而
                    // 无声"的头号嫌疑分支，首次命中打日志（按 asset_id 节流）。
                    // （素材存在但 path 空 = 文字等无文件素材，正常无声不报）
                    static std::map<std::string, bool> s_missing_logged;
                    if (!s_missing_logged.count(c.asset_id)) {
                        s_missing_logged[c.asset_id] = true;
                        std::fprintf(stderr,
                                     "audio: clip=%s referenced asset missing: "
                                     "asset_id='%s' t=%.2fs -> silent (check scene"
                                     "asset table / asset_id chain)\n",
                                     c.id.c_str(), c.asset_id.c_str(),
                                     static_cast<double>(t_us) / 1e6);
                        std::fflush(stderr);
                    }
                }
            }
            auto it = pool.find(c.id);
            if (it != pool.end() && it->second.asset_path != asset_path) {
                pool.erase(it); // 换绑素材：旧条目作废（下拍按新路径重建）
                it = pool.end();
            }
            if (it == pool.end()) {
                AudioPoolEntry e;
                e.asset_path = asset_path;
                if (!asset_path.empty()) {
                    // 【冷却期内直接无声跳过】不开文件、不建线程——无音轨
                    // 素材不再每渲染拍重开（风暴根因，见上方铁律注释）
                    const std::int64_t now_ms = std::chrono::duration_cast<
                        std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
                    auto cd = audioOpenCooldown().find(asset_path);
                    if (cd != audioOpenCooldown().end() && now_ms < cd->second)
                        continue; // 冷却期内：无声（下个冷却窗重试一次）
                    auto ams = std::make_unique<AudioMediaSource>(
                        assets_root, asset_path);
                    if (ams->opened()) {
                        e.source = std::move(ams);
                        audioOpenCooldown().erase(asset_path); // 成功即清冷却
                    } else {
                        // 【无声定位器 2026-11-13】打开失败原为静默（每拍
                        // 重试）——按路径首次打日志，定位"文件不存在/无
                        // 音轨/解码器拒绝"三类无声根因
                        static std::map<std::string, bool> s_openfail_logged;
                        if (!s_openfail_logged.count(asset_path)) {
                            s_openfail_logged[asset_path] = true;
                            std::fprintf(stderr,
                                         "audio: audio source open failed: %s"
                                         "(clip=%s, silent this beat, %llds cooldown before"
                                         " retry; auto-adopt once fixed on disk)\n",
                                         asset_path.c_str(), c.id.c_str(),
                                         static_cast<long long>(kAudioOpenCooldownMs));
                            std::fflush(stderr);
                        }
                        audioOpenCooldown()[asset_path] =
                            now_ms + kAudioOpenCooldownMs;
                    }
                    // opened()=false（无音轨/文件未到达）：不建条目 →
                    // 本拍无声，冷却到期重试（文件到达自动接管，同视频
                    // "prepare 每帧重试"语义，频率受冷却钳制）
                }
                if (!e.source) {
                    if (!kForceSine) continue; // 无音轨 = 无声（不再回退正弦）
                    e.source = std::make_unique<SineAudioSource>(
                        220.0 + static_cast<double>(
                                    std::hash<std::string>{}(c.id) % 661));
                }
                // 【声道契约告警（[S3] 2026-11-11）】IAudioSource 契约：
                // channelCount() 不得超 kMaxSourceChannels(8)。现有实现
                // 构造期已自钳（AudioMediaSource min(8)/Sine 恒 1）不会
                // 触达；此告警是未来新音源（Live NDI 音频等）的启动期
                // 哨兵——超限声明 = 契约违约，引擎按上限截断配读取缓冲
                //（防堆越界），而非运行期静默越界。
                if (e.source &&
                    e.source->channelCount() > kMaxSourceChannels)
                    std::fprintf(stderr,
                                 "audio: contract violation: source channel count %u > "
                                 "kMaxSourceChannels=%u (truncated to cap)"
                                 "clip=%s\n",
                                 e.source->channelCount(),
                                 kMaxSourceChannels, c.id.c_str());
                it = pool.emplace(c.id, std::move(e)).first;
            }
            out.push_back(
                {it->second.source.get(),
                 static_cast<float>(TweenEngine::resolveGain(c, t_us)),
                 // 素材内时间与视频取帧同口径：in_us + (t - start)——
                 // 裁剪片段音画同点位；read 对前后跳自消化 drop/seek
                 c.in_us + (t_us - c.start_us)});
        } // clips
    } // tracks
}

} // namespace ms::audio
