//
// Created by bwll1 on 2024/8/29.
//

#include "CustomSplashScreen.hpp"
#include <QCoreApplication>
#include <QEventLoop>
#include <QGuiApplication>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QSvgRenderer>
#include <QTimer>

namespace {

// 状态带占整体高度比例（与 loading.svg 底部 splash-band 对齐）
constexpr qreal kBandRatio = 0.13;
// 进度条动画：约 60fps，1.6s 一个横扫周期
constexpr int kAnimIntervalMs = 16;
constexpr int kAnimPeriodMs = 1600;
// 状态文字与进度条间距下限（px），保证文字永不压到进度条
constexpr int kTextTrackGapPx = 10;
// 文字颜色：浅色正文 + 深色柔和投影
constexpr QRgb kStatusTextColor = qRgb(0xE8, 0xF1, 0xEE);
constexpr QRgb kStatusTextShadow = qRgb(0x06, 0x0B, 0x0A);
// 滑块颜色：品牌橙渐变（与 logo 菱形呼应）
constexpr QRgb kThumbOrange = qRgb(0xFF, 0x8C, 0x01);
constexpr QRgb kThumbOrangeLight = qRgb(0xFF, 0xB2, 0x59);

} // namespace

CustomSplashScreen::CustomSplashScreen() {
    loadBasePixmap();

    splash = new QSplashScreen(basePixmap);
    splash->setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    splash->show();

    animClock.start();
    animTimer = new QTimer(this);
    animTimer->setInterval(kAnimIntervalMs);
    connect(animTimer, &QTimer::timeout, this, &CustomSplashScreen::render);
    animTimer->start();
    render();
}

CustomSplashScreen::~CustomSplashScreen() {
    if (animTimer) {
        animTimer->stop();
        animTimer->deleteLater();
        animTimer = nullptr;
    }
    if (splash) {
        splash->deleteLater();
        splash = nullptr;
    }
}

void CustomSplashScreen::updateStatus(const QString &status) {
    statusText = status;
    render();
    QCoreApplication::processEvents(QEventLoop::AllEvents);
}

void CustomSplashScreen::finish(QMainWindow *mainWindow) {
    if (animTimer) {
        animTimer->stop();
    }
    if (splash) {
        splash->finish(mainWindow);
    }
}

/**
 * @brief 按主屏 DPR 将 SVG 矢量渲染成高分辨率底图，避免高 DPI 下发虚
 */
void CustomSplashScreen::loadBasePixmap() {
    QSvgRenderer renderer(QStringLiteral(":/images/images/loading.svg"));
    const qreal dpr = qMax<qreal>(1.0,
        QGuiApplication::primaryScreen() ? QGuiApplication::primaryScreen()->devicePixelRatio() : 1.0);
    const QSize deviceSize = renderer.defaultSize() * dpr;

    basePixmap = QPixmap(deviceSize);
    basePixmap.fill(QColor(0x1A, 0x1B, 0x1F));
    QPainter imagePainter(&basePixmap);
    imagePainter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    renderer.render(&imagePainter, QRectF(0, 0, deviceSize.width(), deviceSize.height()));
    imagePainter.end();

    basePixmap.setDevicePixelRatio(dpr);
}

/**
 * @brief 渲染一帧：底图 + 底部状态带（状态文字 + 不定式进度条）
 *
 * 注意：带 DPR 的 pixmap 上 QPainter 使用逻辑坐标系，
 * 所有布局必须基于逻辑尺寸，否则高分屏上会画到可见区域之外。
 */
void CustomSplashScreen::render() {
    if (!splash || rendering) return;
    rendering = true;

    QPixmap composed = basePixmap.copy();
    QPainter painter(&composed);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const qreal dpr = qMax<qreal>(1.0, composed.devicePixelRatio());
    const int w = qRound(composed.width() / dpr);
    const int h = qRound(composed.height() / dpr);

    // 状态带布局：上文字 / 下进度条
    const int bandHeight = qRound(h * kBandRatio);
    const QRect bandRect(0, h - bandHeight, w, bandHeight);
    const int sidePadding = qMax(12, qRound(w * 0.02));
    const int trackSidePad = qMax(24, qRound(w * 0.05));
    const int trackHeight = qMax(3, qRound(h * 0.013));
    const int trackBottomPad = qMax(5, qRound(h * 0.018));
    const int textGap = qMax(kTextTrackGapPx, qRound(h * 0.045));

    const QRect trackRect(trackSidePad, bandRect.bottom() - trackBottomPad - trackHeight,
                          w - trackSidePad * 2, trackHeight);
    const QRect textRect = bandRect.adjusted(sidePadding, qMax(6, qRound(bandHeight * 0.10)),
                                             -sidePadding, -(trackBottomPad + trackHeight + textGap));

    drawStatusText(painter, textRect, trackRect, bandRect);
    drawProgressBar(painter, trackRect);
    painter.end();

    splash->setPixmap(composed);
    splash->raise();
    rendering = false;
}

/**
 * @brief 绘制状态文字（Segoe UI DemiBold，浅色正文 + 柔和投影）
 *
 * 字号按空间自适应缩小；finalTop 钳制保证文字底边与进度条至少留 2px。
 */
void CustomSplashScreen::drawStatusText(QPainter &painter, const QRect &textRect,
                                        const QRect &trackRect, const QRect &bandRect) const {
    QFont font(QStringLiteral("Segoe UI"));
    font.setWeight(QFont::DemiBold);
    font.setPixelSize(qMax(14, qRound(bandRect.height() * 0.37)));
    painter.setFont(font);

    const int flags = Qt::AlignHCenter | Qt::TextWordWrap;
    QFontMetrics fm(font);
    QRect tight = fm.boundingRect(textRect, flags, statusText);
    while ((tight.width() > textRect.width() || tight.height() > textRect.height()) && font.pixelSize() > 9) {
        font.setPixelSize(font.pixelSize() - 1);
        painter.setFont(font);
        fm = QFontMetrics(font);
        tight = fm.boundingRect(textRect, flags, statusText);
    }

    int finalTop = textRect.top() + qMax(0, (textRect.height() - tight.height()) / 2);
    finalTop = qMin(finalTop, trackRect.top() - tight.height() - 2);
    finalTop = qMax(finalTop, bandRect.top() + 2);
    const QRect finalRect(textRect.left(), finalTop, textRect.width(), tight.height());

    const int shadowOffset = qMax(1, qRound(bandRect.height() * 0.017));
    QColor shadowColor(kStatusTextShadow);
    shadowColor.setAlpha(150);
    painter.setPen(shadowColor);
    painter.drawText(finalRect.translated(0, shadowOffset), flags, statusText);
    painter.setPen(QColor(kStatusTextColor));
    painter.drawText(finalRect, flags, statusText);
}

/**
 * @brief 绘制不定式进度条：全宽圆角轨道 + 品牌橙滑块从左向右横扫循环
 */
void CustomSplashScreen::drawProgressBar(QPainter &painter, const QRect &trackRect) const {
    const qreal radius = trackRect.height() / 2.0;

    // 轨道
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 255, 255, 26));
    painter.drawRoundedRect(trackRect, radius, radius);

    // 滑块：smoothstep 缓入缓出，完全滑出右端后从左端重新进入
    const qreal t = (animClock.elapsed() % kAnimPeriodMs) / qreal(kAnimPeriodMs);
    const qreal eased = t * t * (3.0 - 2.0 * t);
    const int thumbWidth = qMax(trackRect.height() * 3, qRound(trackRect.width() * 0.16));
    const int sweep = trackRect.width() + thumbWidth;
    const int thumbX = trackRect.left() + qRound(sweep * eased) - thumbWidth;

    QLinearGradient thumbGrad(thumbX, 0, thumbX + thumbWidth, 0);
    thumbGrad.setColorAt(0.0, QColor(kThumbOrange));
    thumbGrad.setColorAt(1.0, QColor(kThumbOrangeLight));
    painter.setBrush(thumbGrad);

    // 裁剪到轨道圆角范围，滑块不会溢出到左右边距
    QPainterPath trackClip;
    trackClip.addRoundedRect(trackRect, radius, radius);
    painter.save();
    painter.setClipPath(trackClip);
    painter.drawRoundedRect(QRect(thumbX, trackRect.top(), thumbWidth, trackRect.height()), radius, radius);
    painter.restore();
}
