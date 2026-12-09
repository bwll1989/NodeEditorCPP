//
// Created by Administrator on 2023/12/13.
//

#pragma once

#include "QWidget"
#include <QCoreApplication>
#include "QGridLayout"
#include "QPushButton"
#include "QTimeEdit"
#include "QFont"
#include "QEvent"
#include "QSignalBlocker"
#include "TimelineEngine.h"
#include "TimeLineNodeWidget.hpp"
using namespace std;
namespace Nodes
{
    // 【i18n】Nodes 命名空间类：moc context 带命名空间，裸 tr() 查 .qm 会 MISS，
    // 统一显式 QCoreApplication::translate（context=Nodes::TimelineInterface）。
    class TimelineInterface: public QWidget{
        Q_OBJECT
        public:
        explicit TimelineInterface(TimeLineNodeModel* model=nullptr, QWidget *parent = nullptr) :QWidget(parent){
            timeline = new TimelineNodeWidget(model, this);
            timeline->hide();
            timeline->installEventFilter(this);

            this->setLayout(mainlayout);
            this->layout()->setContentsMargins(0,0,0,0);
            startButton = new QPushButton(QCoreApplication::translate("Nodes::TimelineInterface", "播放"), this);
            stopButton = new QPushButton(QCoreApplication::translate("Nodes::TimelineInterface", "停止"), this);
            stopButton->setToolTip(QCoreApplication::translate("Nodes::TimelineInterface", "停止并归零回起点"));
            statusLabel = new QTimeEdit(this);
            statusLabel->setDisplayFormat("hh:mm:ss:zzz");
            statusLabel->setAlignment(Qt::AlignCenter);
            statusLabel->setTime(QTime(0,0,0,0));
            statusLabel->setReadOnly(true);
            statusLabel->setButtonSymbols(QAbstractSpinBox::NoButtons);
            QFont font = statusLabel->font();
            font.setBold(true);
            font.setPointSize(font.pointSize() + 8);
            statusLabel->setFont(font);

            mainlayout->addWidget(statusLabel,0,0,1,3);
            // 走带三分（回归走带惯例，编辑器工具条已有同款）：播放/暂停 toggle（原位定格）
            // + 独立停止（归零回 0 点）。sync 驱动的停止沿定格走 syncFreezePause（不归零），
            // 与此处本地主动停止（归零）语义分立互不干扰。
            mainlayout->addWidget(startButton,1,0,1,2);
            mainlayout->addWidget(stopButton,1,2,1,1);
            startButton->setCheckable(true);

            editButton = new QPushButton(QCoreApplication::translate("Nodes::TimelineInterface", "显示编辑器"), this);
            editButton->setToolTip(QCoreApplication::translate("Nodes::TimelineInterface", "打开时间轴编辑窗口"));
            mainlayout->addWidget(editButton,2,0,1,3);
            this->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

            connect(editButton, &QPushButton::clicked, this, &TimelineInterface::toggleEditorMode);
            connect(startButton, &QPushButton::toggled, this, &TimelineInterface::onStartToggled);
            connect(stopButton, &QPushButton::clicked, this, &TimelineInterface::onStopClicked);

            if (timeline && timeline->model && timeline->model->getClock()) {
                connect(timeline->model->getClock(), &TimeLineNodeClock::timecodePlayingChanged,
                        this, &TimelineInterface::onPlaybackStateChanged);
                // clock onPause 只发 pausePlay 不发 timecodePlayingChanged(false)（源码注释掉），
                // 暂停态按钮回显必须单独监听 pausePlay
                connect(timeline->model->getClock(), &TimeLineNodeClock::pausePlay,
                        this, &TimelineInterface::onPaused);
                connect(timeline->model->getClock(), &TimeLineNodeClock::timecodeFinished,
                        this, &TimelineInterface::onPlaybackFinished);
                connect(timeline->model->getClock(), &TimeLineNodeClock::timecodeChanged,
                        this, &TimelineInterface::onTimeUpdated);
            }
        }

        TimelineNodeWidget* editorWidget() const { return timeline; }

        void toggleEditorMode() {
            if (!timeline) {
                return;
            }
            if (timeline->isVisible() && (timeline->windowFlags() & Qt::Window)) {
                hideEditorWindow();
                return;
            }
            timeline->setParent(nullptr);
            timeline->setWindowTitle(QCoreApplication::translate("Nodes::TimelineInterface", "时间轴编辑器"));
            timeline->setWindowFlags(Qt::Window | Qt::WindowCloseButtonHint | Qt::WindowStaysOnTopHint);
            timeline->setAttribute(Qt::WA_DeleteOnClose, false);
            timeline->setAttribute(Qt::WA_QuitOnClose, false);
            timeline->resize(1000, 600);
            timeline->show();
            timeline->activateWindow();
            timeline->raise();
            editButton->setText(QCoreApplication::translate("Nodes::TimelineInterface", "隐藏编辑器"));
        }

        ~TimelineInterface() override {
            if (timeline) {
                timeline->hide();
                timeline->setParent(this);
            }
        }

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (watched == timeline && event->type() == QEvent::Close) {
                hideEditorWindow();
                return true;
            }
            return QWidget::eventFilter(watched, event);
        }

    private slots:
        void onStartToggled(bool checked) {
            if (!timeline || !timeline->model) {
                return;
            }
            if (checked) {
                timeline->model->onStartPlay();
            } else {
                timeline->model->onPausePlay();   // 播放/暂停 toggle：原位定格；归零移交停止按钮
            }
        }

        void onStopClicked() {
            if (!timeline || !timeline->model) {
                return;
            }
            timeline->model->onStopPlay();        // 本地主动停止：推进停+归零回 0 点
        }

        void onPaused() {
            QSignalBlocker blocker(startButton);
            startButton->setChecked(false);
            startButton->setText(QCoreApplication::translate("Nodes::TimelineInterface", "播放"));
        }

        void onTimeUpdated(const TimeCodeFrame& timecode) {
            if (!timeline || !timeline->model) {
                return;
            }
            statusLabel->setTime(timecode_frame_to_qtime(timecode, timeline->model->getTimeCodeType()));
        }
        /**
         * @brief 监听时钟的播放状态改变信号，自动更新状态文本与按钮
         * @param isPlaying 当前是否在播放
         */
        void onPlaybackStateChanged(bool isPlaying) {
            QSignalBlocker blocker(startButton);
            startButton->setChecked(isPlaying);
            startButton->setText(isPlaying ? QCoreApplication::translate("Nodes::TimelineInterface", "暂停") : QCoreApplication::translate("Nodes::TimelineInterface", "播放"));
        }

        void onPlaybackFinished() {
            QSignalBlocker blocker(startButton);
            startButton->setChecked(false);
            startButton->setText(QCoreApplication::translate("Nodes::TimelineInterface", "播放"));
            statusLabel->setTime(QTime(0, 0, 0, 0));
        }

    private:
        void hideEditorWindow() {
            if (!timeline) {
                return;
            }
            timeline->hide();
            timeline->setParent(this);
            editButton->setText(QCoreApplication::translate("Nodes::TimelineInterface", "显示编辑器"));
        }

    public:
        QGridLayout *mainlayout = new QGridLayout();
        QPushButton *editButton; // 编辑按钮
        TimelineNodeWidget  *timeline;
        QPushButton *startButton;
        QPushButton *stopButton;   // 独立停止键：归零回 0 点（本地主动停止；与 sync 停止沿定格分立）
        QTimeEdit *statusLabel;
    };
}


