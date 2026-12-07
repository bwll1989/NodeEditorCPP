// ============================================================================
//  PluginDefinition.cpp —— Curve1D 一维曲线片段插件实现（type = "Curve1D"）
// ============================================================================

#include "PluginDefinition.hpp"

#include "Curve1DClipModel.hpp"

#include "Curve1DClipSection.hpp"       // 同目录：曲线编辑区（UI 扩展点）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（MediaCore）

Plugin::Plugin() = default; // 无参：QPluginLoader 实例化（对齐节点构造签名）

QString Plugin::clipType() const { return CLIP_TYPE; }

AbstractClipModel* Plugin::createModel(qint64 startUs) {
    return new Curve1DClipModel(startUs);
}

QWidget* Plugin::createPropertySection(ms::ClipSectionContext* ctx,
                                       QWidget* parent) {
    if (!ctx || !ctx->clip) return nullptr; // ctx 已类型化（P3-B），直用成员
    return new ms::Curve1DClipSection(*ctx, parent);
}
