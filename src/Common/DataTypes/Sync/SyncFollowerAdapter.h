//
// Created by WuBin on 2026/12/10.
// SyncFollowerAdapter——v2 从机基类的 std::function 组合适配器（仅头文件）。
//
// ============================================================================
// 【单一副本铁律】四命令动作 + domain() 全部映射到 std::function 成员，
// 各无钟从机节点（Curve×3/Universe 渲染侧等）只需一组 lambda，禁止各节点
// 抄基类样板（结构副本漂移是本工程已知病）。
//
// 用法：
//   m_follower = std::make_unique<SyncFollowerAdapter>(
//       SyncFollowerBase::Mode::Clockless);
//   m_follower->onPlay([this](const SyncCommand& c) { ...; return expected<void,Refusal>{}; })
//              .onStop([this](const SyncCommand& c) { ...; })
//              .onLocate([this](const SyncCommand& c) { ...; })
//              .onCorrection([this](double err, SyncFollowerBase::Correct how) { ...; })
//              .domainFn([this]{ return DomainMap{...}; });
//   连线建立：m_follower->attach(SyncChannelRegistry::instance().resolve(v1Source.get()));
//             （指针键控：源 SyncSharedState 实例地址即通道身份）
//   输入清空：m_follower->detach();
// ============================================================================
#pragma once

#include "SyncFollowerBase.h"
#include <functional>
#include <utility>

namespace NodeDataTypes {
namespace syncv2 {

class SyncFollowerAdapter : public SyncFollowerBase
{
public:
    using PlayFn       = std::function<expected<void, Refusal>(const SyncCommand&)>;
    using SimpleFn     = std::function<void(const SyncCommand&)>;
    using CorrectionFn = std::function<void(double, Correct)>;
    using DomainFn     = std::function<DomainMap()>;

    explicit SyncFollowerAdapter(Mode m, QObject* parent = nullptr)
        : SyncFollowerBase(m, parent)
    {
    }

    /// 链式装配（lambda 成员在 attach 之前设置即可，attach 后更换亦合法）
    SyncFollowerAdapter& onPlay(PlayFn f)       { m_onPlay = std::move(f);       return *this; }
    SyncFollowerAdapter& onStop(SimpleFn f)     { m_onStop = std::move(f);       return *this; }
    SyncFollowerAdapter& onLocate(SimpleFn f)   { m_onLocate = std::move(f);     return *this; }
    SyncFollowerAdapter& onCorrection(CorrectionFn f) { m_onCorrection = std::move(f); return *this; }
    SyncFollowerAdapter& domainFn(DomainFn f)   { m_domainFn = std::move(f);     return *this; }

protected:
    expected<void, Refusal> applyPlay(const SyncCommand& cmd) override
    {
        if (!m_onPlay) return {};   // 未装配：视为成功消费（Clockless 空实现语义）
        return m_onPlay(cmd);
    }
    void applyStop(const SyncCommand& cmd) override
    {
        if (m_onStop) m_onStop(cmd);
    }
    void applyLocate(const SyncCommand& cmd) override
    {
        if (m_onLocate) m_onLocate(cmd);
    }
    void applyCorrection(double errSec, Correct how) override
    {
        if (m_onCorrection) m_onCorrection(errSec, how);
    }
    DomainMap domain() const override
    {
        return m_domainFn ? m_domainFn() : DomainMap{};
    }

private:
    PlayFn       m_onPlay;
    SimpleFn     m_onStop;
    SimpleFn     m_onLocate;
    CorrectionFn m_onCorrection;
    DomainFn     m_domainFn;
};

} // namespace syncv2
} // namespace NodeDataTypes
