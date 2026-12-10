/**
 * @file VlcRemoteInterface.hpp
 * @brief VLC Remote 嵌入式界面（布局对齐 Mpv / SlideShow）
 *
 * 主机/端口/密码 → Index/播放/停止 → 连接与状态 → 播放列表。
 * 密码仅本地配置，不进属性系统。
 */
#pragma once

#include <QWidget>
#include <QLabel>
#include <QPushButton>
#include <QLineEdit>
#include <QSpinBox>
#include <QListWidget>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QCoreApplication>

namespace Nodes
{
    class VlcRemoteInterface : public QWidget
    {
    public:
        explicit VlcRemoteInterface(QWidget *parent = nullptr)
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

            hostEdit->setText(QStringLiteral("127.0.0.1"));
            portSpinBox->setRange(1, 65535);
            portSpinBox->setValue(8080);
            passwordEdit->setEchoMode(QLineEdit::Password);
            passwordEdit->setPlaceholderText(QCoreApplication::translate("Nodes::VlcRemoteInterface", "与 VLC Lua HTTP 密码一致"));

            indexSpinBox->setMinimum(0);
            indexSpinBox->setMaximum(9999);
            indexSpinBox->setValue(0);
            indexSpinBox->setToolTip(QCoreApplication::translate("Nodes::VlcRemoteInterface", "播放列表排序号（从 0 起）"));

            playButton->setText(QStringLiteral("Play"));
            playButton->setToolTip(QCoreApplication::translate("Nodes::VlcRemoteInterface", "按当前 Index 切换播放"));
            stopButton->setText(QStringLiteral("Stop"));
            stopButton->setToolTip(QCoreApplication::translate("Nodes::VlcRemoteInterface", "停止当前播放（不影响 Index）"));

            connectionLabel->setFlat(true);
            connectionLabel->setCheckable(true);
            connectionLabel->setEnabled(false);
            connectionLabel->setText(QStringLiteral("Connect: Disconnected"));
            connectionLabel->setStyleSheet(QStringLiteral("color: red; font-weight: bold;"));

            statusLabel->setWordWrap(true);
            statusLabel->setStyleSheet(QStringLiteral("color: gray;"));
            statusLabel->setText(QStringLiteral("Status: —"));

            addRow(QStringLiteral("Host:"), hostEdit);
            addRow(QStringLiteral("Port:"), portSpinBox);
            addRow(QStringLiteral("Password:"), passwordEdit);
            addRow(QStringLiteral("Index:"), indexSpinBox);

            auto *actionRow = new QWidget();
            auto *actionLayout = new QHBoxLayout(actionRow);
            actionLayout->setContentsMargins(0, 0, 0, 0);
            actionLayout->setSpacing(8);
            actionLayout->addWidget(playButton, 1);
            actionLayout->addWidget(stopButton, 1);
            layout->addWidget(actionRow);

            layout->addWidget(connectionLabel);
            layout->addWidget(statusLabel);

            layout->addWidget(new QLabel(QStringLiteral("Playlist:")));
            playlistWidget->setMinimumHeight(120);
            layout->addWidget(playlistWidget, 1);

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

        QLineEdit *hostEdit = new QLineEdit();
        QSpinBox *portSpinBox = new QSpinBox();
        QLineEdit *passwordEdit = new QLineEdit();
        QSpinBox *indexSpinBox = new QSpinBox();
        QPushButton *playButton = new QPushButton();
        QPushButton *stopButton = new QPushButton();
        QPushButton *connectionLabel = new QPushButton();
        QLabel *statusLabel = new QLabel();
        QListWidget *playlistWidget = new QListWidget();
    };
}
