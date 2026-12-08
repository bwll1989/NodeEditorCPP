// ============================================================================
//  PluginDefinition.cpp —— Jump 跳转片段插件实现（type = "Jump"）
// ============================================================================

#include "PluginDefinition.hpp"

#include "JumpClipModel.hpp"

#include "JumpClipSection.hpp"          // 同目录：目标配置区（UI 扩展点）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（MediaCore）

Plugin::Plugin() = default; // 无参：QPluginLoader 实例化（对齐节点构造签名）

QString Plugin::clipType() const { return CLIP_TYPE; }

AbstractClipModel* Plugin::createModel(qint64 startUs) {
    return new JumpClipModel(startUs);
}

QWidget* Plugin::createPropertySection(ms::ClipSectionContext* ctx,
                                       QWidget* parent) {
    if (!ctx || !ctx->clip) return nullptr;
    return new ms::JumpClipSection(*ctx, parent);
}
