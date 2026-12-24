// ============================================================================
//  PluginDefinition.cpp —— 测试图片段插件实现（type = "TestPattern"）
// ============================================================================

#include "PluginDefinition.hpp"

#include "TestPatternClipModel.hpp"
#include "TestPatternClipSection.hpp"

Plugin::Plugin() = default; // 无参：QPluginLoader 实例化（对齐节点构造签名）

QString Plugin::clipType() const { return CLIP_TYPE; }

AbstractClipModel* Plugin::createModel(qint64 startUs) {
    return new TestPatternClipModel(startUs); // parent 由适配器随后 setParent
}

QWidget* Plugin::createPropertySection(ms::ClipSectionContext* ctx,
                                       QWidget* parent) {
    // 绑定素材现查（ctx.clip->asset_id）：非 TestPattern 素材（含未绑定）
    // 不给专属区（同 LiveClipSection 工厂守卫——面板只含通用区）
    if (ctx && ctx->scene && ctx->clip) {
        if (const ms::Asset* a = ctx->scene->findAsset(ctx->clip->asset_id);
            a && a->kind == ms::AssetKind::TestPattern)
            return new ms::TestPatternClipSection(*ctx, parent);
    }
    return nullptr;
}
