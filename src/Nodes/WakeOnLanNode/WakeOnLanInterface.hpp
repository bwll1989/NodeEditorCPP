/**
 * @file WakeOnLanInterface.hpp
 * @brief Wake-on-LAN node embedded panel: MAC / Target / Port / Repeat / Send
 */
#pragma once

#include <QCoreApplication>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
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

            grid->addWidget(new QLabel(QStringLiteral("Target:")), 1, 0);
            targetEdit->setText(QStringLiteral("255.255.255.255"));
            targetEdit->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface",
                "UDP broadcast address, e.g. 255.255.255.255 or 192.168.1.255"));
            grid->addWidget(targetEdit, 1, 1, 1, 3);

            grid->addWidget(new QLabel(QStringLiteral("Port:")), 2, 0);
            portSpinBox->setRange(1, 65535);
            portSpinBox->setValue(WakeOnLan::kDefaultPort);
            portSpinBox->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "UDP destination port (usually 9 or 7)"));
            grid->addWidget(portSpinBox, 2, 1);

            grid->addWidget(new QLabel(QStringLiteral("Repeat:")), 2, 2);
            repeatSpinBox->setRange(1, 10);
            repeatSpinBox->setValue(3);
            repeatSpinBox->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Number of magic packets per trigger"));
            grid->addWidget(repeatSpinBox, 2, 3);

            grid->addWidget(new QLabel(QStringLiteral("Interval:")), 3, 0);
            intervalSpinBox->setRange(10, 5000);
            intervalSpinBox->setValue(100);
            intervalSpinBox->setSuffix(QStringLiteral(" ms"));
            intervalSpinBox->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Delay between repeated packets"));
            grid->addWidget(intervalSpinBox, 3, 1, 1, 3);

            mainLayout->addLayout(grid);

            sendButton->setText(QCoreApplication::translate("Nodes::WakeOnLanInterface", "Send"));
            sendButton->setToolTip(QCoreApplication::translate(
                "Nodes::WakeOnLanInterface", "Send a Wake-on-LAN magic packet now"));
            mainLayout->addWidget(sendButton);

            statusLabel->setText(QStringLiteral("Ready"));
            statusLabel->setWordWrap(true);
            mainLayout->addWidget(statusLabel);

            setMinimumWidth(290);
        }

        void updateStatus(bool ok, const QString &message)
        {
            statusLabel->setText(message);
            statusLabel->setStyleSheet(ok ? QStringLiteral("color: green;")
                                          : QStringLiteral("color: red;"));
        }

        QLineEdit *macEdit = new QLineEdit();
        QLineEdit *targetEdit = new QLineEdit();
        QSpinBox *portSpinBox = new QSpinBox();
        QSpinBox *repeatSpinBox = new QSpinBox();
        QSpinBox *intervalSpinBox = new QSpinBox();
        QPushButton *sendButton = new QPushButton();
        QLabel *statusLabel = new QLabel();
    };
} // namespace Nodes
