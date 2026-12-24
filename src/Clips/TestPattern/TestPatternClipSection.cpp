// ============================================================================
//  TestPatternClipSection 实现 —— 测试图片段专属编辑区（图案选择/速度）
// ============================================================================

#include "TestPatternClipSection.hpp"

#include <QComboBox>
#include <QDoubleSpinBox>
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
struct PatternDesc {
    const char* name;  ///< 协议串（PatternPayload.name）
    const char* label; ///< 显示名
    bool animated;     ///< 动态图案（速度控件可用）
};
constexpr PatternDesc kPatterns[] = {
    {"smpte",      QT_TR_NOOP("SMPTE 彩条"),  false},
    {"gray",       QT_TR_NOOP("灰阶条"),      false},
    {"grid",       QT_TR_NOOP("网格准星"),    false},
    {"checker",    QT_TR_NOOP("棋盘格"),      false},
    {"scroll",     QT_TR_NOOP("滚动条纹"),    true},
    {"framecount", QT_TR_NOOP("帧计数"),      true},
};

/// 下拉中按协议串 data 找项索引（未知名回落 0 = smpte 默认）
int findIndexByData(const QComboBox* box, const QString& data) {
    for (int i = 0; i < box->count(); ++i)
        if (box->itemData(i).toString() == data) return i;
    return 0;
}

/// 当前选中图案是否动态（速度控件可用性；未知 data 按静态处理）
bool currentDescAnimated(const QComboBox* box) {
    const QString d = box->currentData().toString();
    for (const auto& p : kPatterns)
        if (d == p.name) return p.animated;
    return false; // 未知名 = smpte = 静态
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
    pattern_ = new QComboBox(box);
    pattern_->setObjectName("patternName"); // 测试定位锚
    for (const auto& p : kPatterns) {
        pattern_->addItem(QString::fromUtf8(p.label),
                          QString::fromLatin1(p.name));
    }
    pattern_->setToolTip(tr(
        "内置测试图案：SMPTE 彩条（色彩校准）/ 灰阶（亮度层次）/ "
        "网格准星（对位与几何畸变）/ 棋盘（对齐参照）/ 滚动条纹（延迟测量）/"
        "帧计数（帧率与延迟校验）。"));
    lay->addRow(tr("图案"), pattern_);

    // ---- 速度倍率（动态图案：滚动条纹；静态图案置灰）-----------------------
    speed_ = new QDoubleSpinBox(box);
    speed_->setObjectName("patternSpeed"); // 测试定位锚
    speed_->setRange(0.0, 20.0);
    speed_->setSingleStep(0.25);
    speed_->setDecimals(2);
    speed_->setSuffix(QStringLiteral("x"));
    speed_->setToolTip(tr("动态图案速度倍率（1.0 = 基准速度；静态图案忽略）"));
    lay->addRow(tr("速度"), speed_);

    root->addWidget(box);

    // ---- 预填（connect 之前，不触发写回）+ 信号连接 -------------------------
    refreshFrom(asset);
    connect(pattern_, &QComboBox::currentIndexChanged,
            this, &TestPatternClipSection::onEdited);
    connect(speed_, qOverload<double>(&QDoubleSpinBox::valueChanged),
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
    a.pattern_name  = pattern_->currentData().toString().toStdString();
    a.pattern_speed = speed_->value();
}

void TestPatternClipSection::refreshFrom(const Asset& a) {
    const QSignalBlocker b1(pattern_);
    const QSignalBlocker b2(speed_);
    pattern_->setCurrentIndex(findIndexByData(pattern_,
                                              QString::fromStdString(
                                                  a.pattern_name)));
    speed_->setValue(a.pattern_speed);
    // 静态图案速度置灰（无动画语义；动态图案恢复可编辑）
    speed_->setEnabled(currentDescAnimated(pattern_));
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
