// ============================================================================
//  PluginDefinition.cpp —— Wait 等待片段插件实现（type = "Wait"）
// ============================================================================

#include "PluginDefinition.hpp"

#include "WaitClipModel.hpp"

#include "WaitClipSection.hpp"          // 同目录：超时配置区（UI 扩展点）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（MediaCore）

Plugin::Plugin() = default; // 无参：QPluginLoader 实例化（对齐节点构造签名）

QString Plugin::clipType() const { return CLIP_TYPE; }

AbstractClipModel* Plugin::createModel(qint64 startUs) {
    return new WaitClipModel(startUs);
}

QWidget* Plugin::createPropertySection(ms::ClipSectionContext* ctx,
                                       QWidget* parent) {
    if (!ctx || !ctx->clip) return nullptr;
    return new ms::WaitClipSection(*ctx, parent);
}
