/**
 * @file WakeOnLanInterface.hpp
 * @brief Wake-on-LAN node embedded panel: MAC / NIC selector / Repeat / Interval / Send
 */
#pragma once

#include <QComboBox>
#include <QCoreApplication>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStyle>
#include <QVBoxLayout>
#include <QWidget>

#include "WakeOnLanPacket.hpp"

namespace Nodes
{
    class WakeOnLanInterface : public QWidget
    {
    public:
        explicit WakeOnLanInterface(QWidget *parent = nullptr)
            : QWidget(parent)
        {
            auto *mainLayout = new QVBoxLayout(this);
            mainLayout->setContentsMargins(6, 6, 6, 6);
            mainLayout->setSpacing(6);

            auto *grid = new QGridLayout();
            grid->setContentsMargins(0, 0, 0, 0);
            grid->setHorizontalSpacing(8);
            grid->setVerticalSpacing(5);

            grid->addWidget(new QLabel(QStringLiteral("MAC:")), 0, 0);
            macEdit->setPlaceholderText(QStringLiteral("AA:BB:CC:DD:EE:FF"));
            macEdit->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Target computer NIC MAC address (hex)"));
            grid->addWidget(macEdit, 0, 1, 1, 3);

            grid->addWidget(new QLabel(QStringLiteral("NIC:")), 1, 0);
            interfaceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            interfaceCombo->setMinimumContentsLength(24);
            interfaceCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

            interfaceRefreshButton->setIcon(style()->standardIcon(QStyle::SP_BrowserReload));
            interfaceRefreshButton->setFixedSize(24, 24);
            interfaceRefreshButton->setStyleSheet(QStringLiteral("QPushButton { padding: 0px; }"));
            interfaceRefreshButton->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Refresh network interface list"));

            // 网卡下拉框与刷新按钮贴齐（零间距），刷新按钮靠到面板右边缘
            auto *nicRow = new QHBoxLayout();
            nicRow->setContentsMargins(0, 0, 0, 0);
            nicRow->setSpacing(0);
            nicRow->addWidget(interfaceCombo, 1);
            nicRow->addWidget(interfaceRefreshButton);
            grid->addLayout(nicRow, 1, 1, 1, 3);

            grid->addWidget(new QLabel(QStringLiteral("Repeat:")), 2, 0);
            repeatSpinBox->setRange(1, 10);
            repeatSpinBox->setValue(3);
            repeatSpinBox->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Number of magic packets per trigger"));
            grid->addWidget(repeatSpinBox, 2, 1);

            grid->addWidget(new QLabel(QStringLiteral("Interval:")), 2, 2);
            intervalSpinBox->setRange(10, 5000);
            intervalSpinBox->setValue(100);
            intervalSpinBox->setSuffix(QStringLiteral(" ms"));
            intervalSpinBox->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Delay between repeated packets"));
            grid->addWidget(intervalSpinBox, 2, 3);

            mainLayout->addLayout(grid);

            sendButton->setText(QCoreApplication::translate("Nodes::WakeOnLanInterface", "Send"));
            sendButton->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Send a Wake-on-LAN magic packet now"));
            mainLayout->addWidget(sendButton);

            setMinimumWidth(360);
        }

        QLineEdit *macEdit = new QLineEdit();
        QComboBox *interfaceCombo = new QComboBox();
        QPushButton *interfaceRefreshButton = new QPushButton();
        QSpinBox *repeatSpinBox = new QSpinBox();
        QSpinBox *intervalSpinBox = new QSpinBox();
        QPushButton *sendButton = new QPushButton();
    };
} // namespace Nodes
