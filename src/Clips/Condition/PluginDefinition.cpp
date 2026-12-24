// ============================================================================
//  PluginDefinition.cpp —— Condition 条件跳转片段插件实现（type = "Condition"）
// ============================================================================

#include "PluginDefinition.hpp"

#include "ConditionClipModel.hpp"

#include "ConditionClipSection.hpp"     // 同目录：条件+双目标配置区（UI 扩展点）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（MediaCore）

Plugin::Plugin() = default; // 无参：QPluginLoader 实例化（对齐节点构造签名）

QString Plugin::clipType() const { return CLIP_TYPE; }

AbstractClipModel* Plugin::createModel(qint64 startUs) {
    return new ConditionClipModel(startUs);
}

QWidget* Plugin::createPropertySection(ms::ClipSectionContext* ctx,
                                       QWidget* parent) {
    if (!ctx || !ctx->clip) return nullptr;
    return new ms::ConditionClipSection(*ctx, parent);
}
