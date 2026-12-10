/**
 * @file MpvControllerInterface.hpp
 * @brief MPV Controller 嵌入式界面（布局对齐 SlideShow / VLC Remote）
 *
 * Base URL → Index/播放/停止/循环 → 连接与状态 → 媒体列表。
 */
#pragma once

#include <QWidget>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QListWidget>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QCoreApplication>

namespace Nodes
{
    class MpvControllerInterface : public QWidget
    {
    public:
        explicit MpvControllerInterface(QWidget *parent = nullptr)
        {
            auto *layout = new QVBoxLayout(this);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(6);

            const auto addRow = [layout](const QString &labelText, QWidget *editor) {
                auto *row = new QWidget();
                auto *rowLayout = new QHBoxLayout(row);
                rowLayout->setContentsMargins(0, 0, 0, 0);
                rowLayout->setSpacing(8);
                rowLayout->addWidget(new QLabel(labelText));
                rowLayout->addWidget(editor, 1);
                layout->addWidget(row);
            };

            baseUrlEdit->setPlaceholderText(QStringLiteral("http://127.0.0.1:8995"));
            baseUrlEdit->setText(QStringLiteral("http://127.0.0.1:8995"));

            indexSpinBox->setMinimum(0);
            indexSpinBox->setMaximum(9999);
            indexSpinBox->setValue(0);
            indexSpinBox->setToolTip(QCoreApplication::translate("Nodes::MpvControllerInterface", "媒体库排序号（从 0 起）"));

            playButton->setText(QStringLiteral("Play"));
            playButton->setToolTip(QCoreApplication::translate("Nodes::MpvControllerInterface", "按当前 Index 播放媒体"));
            stopButton->setText(QStringLiteral("Stop"));
            stopButton->setToolTip(QCoreApplication::translate("Nodes::MpvControllerInterface", "停止当前播放（不影响 Index）"));

            loopCheckBox->setText(QStringLiteral("Loop"));
            loopCheckBox->setChecked(false);
            loopCheckBox->setToolTip(QCoreApplication::translate("Nodes::MpvControllerInterface", "单文件循环（file）；关闭为 off"));

            connectionLabel->setFlat(true);
            connectionLabel->setCheckable(true);
            connectionLabel->setEnabled(false);
            connectionLabel->setText(QStringLiteral("Connect: Disconnected"));
            connectionLabel->setStyleSheet(QStringLiteral("color: red; font-weight: bold;"));

            statusLabel->setWordWrap(true);
            statusLabel->setStyleSheet(QStringLiteral("color: gray;"));
            statusLabel->setText(QStringLiteral("Status: —"));

            addRow(QStringLiteral("Base URL:"), baseUrlEdit);
            addRow(QStringLiteral("Index:"), indexSpinBox);

            auto *actionRow = new QWidget();
            auto *actionLayout = new QHBoxLayout(actionRow);
            actionLayout->setContentsMargins(0, 0, 0, 0);
            actionLayout->setSpacing(8);
            actionLayout->addWidget(playButton, 1);
            actionLayout->addWidget(stopButton, 1);
            actionLayout->addWidget(loopCheckBox);
            layout->addWidget(actionRow);

            layout->addWidget(connectionLabel);
            layout->addWidget(statusLabel);

            layout->addWidget(new QLabel(QCoreApplication::translate("Nodes::MpvControllerInterface", "媒体列表:")));
            mediaListWidget->setMinimumHeight(120);
            layout->addWidget(mediaListWidget, 1);

            setMinimumSize(320, 400);
        }

        void updateConnectionStatus(bool connected)
        {
            connectionLabel->setChecked(connected);
            connectionLabel->setText(connected
                                         ? QStringLiteral("Connect: Connected")
                                         : QStringLiteral("Connect: Disconnected"));
            connectionLabel->setStyleSheet(connected
                                               ? QStringLiteral("color: green; font-weight: bold;")
                                               : QStringLiteral("color: red; font-weight: bold;"));
        }

        QLineEdit *baseUrlEdit = new QLineEdit();
        QSpinBox *indexSpinBox = new QSpinBox();
        QPushButton *playButton = new QPushButton();
        QPushButton *stopButton = new QPushButton();
        QCheckBox *loopCheckBox = new QCheckBox();
        QPushButton *connectionLabel = new QPushButton();
        QLabel *statusLabel = new QLabel();
        QListWidget *mediaListWidget = new QListWidget();
    };
}
