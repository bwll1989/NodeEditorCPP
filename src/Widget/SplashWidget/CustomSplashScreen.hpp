//
// Created by bwll1 on 2024/8/29.
//

#pragma once
#include <QElapsedTimer>
#include <QMainWindow>
#include <QObject>
#include <QPixmap>
#include <QSplashScreen>
#include <QString>

class QPainter;
class QTimer;

/**
 * @brief 应用启动画面
 *
 * 底图为 res/images/loading.svg（按屏幕 DPR 矢量渲染保证高分屏清晰度），
 * 底部暗色状态带由 C++ 动态绘制：状态文字 + 全宽横扫的不定式进度条。
 */
class CustomSplashScreen : public QObject {
    Q_OBJECT

public:
    explicit CustomSplashScreen();
    ~CustomSplashScreen() override;

public slots:
    /**
     * @brief 更新状态文本并立即刷新显示
     * @param status 状态描述文本
     */
    void updateStatus(const QString &status);

    /**
     * @brief 停止动画并关闭启动界面（主窗口就绪后调用）
     * @param mainWindow 主窗口指针
     */
    void finish(QMainWindow *mainWindow);

private:
    void loadBasePixmap();
    void render();
    void drawStatusText(QPainter &painter, const QRect &textRect,
                        const QRect &trackRect, const QRect &bandRect) const;
    void drawProgressBar(QPainter &painter, const QRect &trackRect) const;

    QSplashScreen *splash = nullptr;
    QTimer *animTimer = nullptr;      // 进度条动画驱动
    QElapsedTimer animClock;          // 动画相位时钟
    QPixmap basePixmap;               // 底图（不含文字），带 DPR
    QString statusText;
    bool rendering = false;           // render 重入保护
};
