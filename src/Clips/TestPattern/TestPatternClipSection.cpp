// ============================================================================
//  TestPatternClipSection 实现 —— 测试图片段专属编辑区（图案选择；
//  2026-12-24 用户定案删除速度倍率控件——动态图案固定基准速度）
// ============================================================================

#include "TestPatternClipSection.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace ms {

namespace {

/// 图案下拉表（data = 协议串，与 PatternMediaSource::parsePatternName
/// 同名值——两端同源：本表只发协议串，渲染实现归 PatternMediaSource；
/// 加图案 = 渲染端 switch + 本表各一行）。
/// 标签用 QT_TRANSLATE_NOOP 显式绑定本类 context（QT_TR_NOOP 在匿名
/// namespace 会错落 ms 命名空间 context，lupdate 警告 + 运行期查表 MISS）。
struct PatternDesc {
    const char* name;  ///< 协议串（PatternPayload.name）
    const char* label; ///< 显示名（中文源文，tr() 查表见下）
};
constexpr PatternDesc kPatterns[] = {
    {"smpte",      QT_TRANSLATE_NOOP("ms::TestPatternClipSection", "SMPTE 彩条") },
    {"gray",       QT_TRANSLATE_NOOP("ms::TestPatternClipSection", "灰阶条") },
    {"grid",       QT_TRANSLATE_NOOP("ms::TestPatternClipSection", "网格准星") },
    {"checker",    QT_TRANSLATE_NOOP("ms::TestPatternClipSection", "棋盘格") },
    {"scroll",     QT_TRANSLATE_NOOP("ms::TestPatternClipSection", "滚动条纹") },
    {"framecount", QT_TRANSLATE_NOOP("ms::TestPatternClipSection", "帧计数") },
    {"texture",    QT_TRANSLATE_NOOP("ms::TestPatternClipSection", "彩色纹理") },
};

/// 下拉中按协议串 data 找项索引（未知名回落 0 = smpte 默认）
int findIndexByData(const QComboBox* box, const QString& data) {
    for (int i = 0; i < box->count(); ++i)
        if (box->itemData(i).toString() == data) return i;
    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// 构造：控件树 + 预填 + 信号连接（预填在 connect 之前，不触发写回）
// ---------------------------------------------------------------------------
TestPatternClipSection::TestPatternClipSection(const ClipSectionContext& ctx,
                                               QWidget* parent)
    : QWidget(parent), ctx_(ctx) {
    const Asset* src = boundAsset();
    static const Asset kEmpty{};
    const Asset& asset = src ? *src : kEmpty;

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto* box = new QGroupBox(tr("测试图"), this);
    auto* lay = new QFormLayout(box);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    // ---- 图案选择（data = 协议串，与渲染端 parsePatternName 同名值）--------
    // label 存 QT_TR_NOOP 标注的中文源文，此处经 tr() 查表（i18n：en/ja/
    // zh_TW/fr 由 flow_<lang>.qm 提供译文，context = TestPatternClipSection）
    pattern_ = new QComboBox(box);
    pattern_->setObjectName("patternName"); // 测试定位锚
    for (const auto& p : kPatterns) {
        pattern_->addItem(tr(p.label), QString::fromLatin1(p.name));
    }
    pattern_->setToolTip(tr(
        "内置测试图案：SMPTE 彩条（色彩校准）/ 灰阶（亮度层次）/ "
        "网格准星（对位与几何畸变）/ 棋盘（对齐参照）/ 滚动条纹（延迟测量）/"
        "帧计数（25fps 循环 0..24，端到端延迟帧数直读）/ "
        "彩色纹理（多屏色彩一致性）。"));
    lay->addRow(tr("图案"), pattern_);

    root->addWidget(box);

    // ---- 预填（connect 之前，不触发写回）+ 信号连接 -------------------------
    refreshFrom(asset);
    connect(pattern_, &QComboBox::currentIndexChanged,
            this, &TestPatternClipSection::onEdited);
}

// ---------------------------------------------------------------------------
// 宿主广播灌值（模型→面板向）：按当前绑定现查素材 → refreshFrom
// ---------------------------------------------------------------------------
void TestPatternClipSection::refreshFromClip(const ms::Clip* clip) {
    Q_UNUSED(clip); // boundAsset 按 ctx 内 asset_id 现查（换绑安全）
    if (const Asset* a = boundAsset()) refreshFrom(*a);
}

// ---------------------------------------------------------------------------
// onEdited：控件值 → 素材 + on_edited 落定（宿主镜像 + sceneEdited + 广播）
// ---------------------------------------------------------------------------
void TestPatternClipSection::onEdited() {
    Asset* a = writableAsset();
    if (!a) return;
    applyTo(*a);
    if (ctx_.on_edited) ctx_.on_edited();
}

void TestPatternClipSection::applyTo(Asset& a) const {
    a.pattern_name = pattern_->currentData().toString().toStdString();
}

void TestPatternClipSection::refreshFrom(const Asset& a) {
    const QSignalBlocker b1(pattern_);
    pattern_->setCurrentIndex(findIndexByData(pattern_,
                                              QString::fromStdString(
                                                  a.pattern_name)));
}

const Asset* TestPatternClipSection::boundAsset() const {
    const Clip* c = boundClip();
    if (!c || !ctx_.scene) return nullptr;
    const Asset* a = ctx_.scene->findAsset(c->asset_id);
    return (a && a->kind == AssetKind::TestPattern) ? a : nullptr;
}

Asset* TestPatternClipSection::writableAsset() {
    Clip* c = boundClip();
    if (!c || !ctx_.scene) return nullptr;
    for (auto& a : ctx_.scene->assets)
        if (a.id == c->asset_id && a.kind == AssetKind::TestPattern) return &a;
    return nullptr;
}

Clip* TestPatternClipSection::boundClip() {
    if (ctx_.clip_lookup) return ctx_.clip_lookup();
    return ctx_.clip; // 无 lookup（旧宿主）兜底工厂时刻快照
}
const Clip* TestPatternClipSection::boundClip() const {
    return ctx_.clip_lookup ? ctx_.clip_lookup() : ctx_.clip;
}

} // namespace ms