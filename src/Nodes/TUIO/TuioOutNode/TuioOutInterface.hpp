#pragma once
//
// Created by WuBin on 2026/12/28.
//
// Embedded widget for the TUIO Out node: target host, UDP port, y-flip
// toggle and a live one-line frame summary. Layout mirrors TuioInInterface.
//
// Created with WorkBuddy.

#include <QWidget>
#include <QLabel>
#include <QLineEdit>
#include <QCheckBox>
#include <QGridLayout>
#include <QSpacerItem>
#include <QSizePolicy>
#include "Common/GUI/Elements/IntDragValueWidget/IntDragValueWidget.hpp"

namespace Nodes
{
    class TuioOutInterface : public QWidget {
        Q_OBJECT
    public:
        explicit TuioOutInterface(QWidget *parent = nullptr)
        {
            main_layout = new QGridLayout(this);
            main_layout->setContentsMargins(0, 0, 0, 0);
            main_layout->setSpacing(6);

            hostEdit->setPlaceholderText(QStringLiteral("127.0.0.1"));
            portSpinBox->setRange(0, 65535);
            portSpinBox->setValue(3333);
            statusEdit->setReadOnly(true);
            statusEdit->setPlaceholderText(QStringLiteral("no TUIO frames sent yet"));

            main_layout->addWidget(hostLabel, 0, 0);
            main_layout->addWidget(hostEdit, 0, 1);
            main_layout->addWidget(portLabel, 1, 0);
            main_layout->addWidget(portSpinBox, 1, 1);
            main_layout->addWidget(flipYCheck, 2, 1);
            main_layout->addWidget(statusLabel, 3, 0);
            main_layout->addWidget(statusEdit, 3, 1);
            main_layout->addItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding), 4, 0, 1, 2);
            main_layout->setRowStretch(4, 1);
            main_layout->setColumnStretch(0, 1);
            main_layout->setColumnStretch(1, 2);

            connect(hostEdit, &QLineEdit::editingFinished,
                    this, [this]() { emit hostChanged(hostEdit->text()); });
            connect(portSpinBox, &IntDragValueWidget::valueChanged,
                    this, [this]() { emit portChanged(portSpinBox->value()); });
            connect(flipYCheck, &QCheckBox::toggled,
                    this, &TuioOutInterface::flipYChanged);
            setLayout(main_layout);
        }

        void setStatus(const QString &text) { statusEdit->setText(text); }

    signals:
        void hostChanged(const QString &host);
        void portChanged(const int &port);
        void flipYChanged(bool flip);

    public:
        QGridLayout *main_layout = nullptr;
        QLineEdit *hostEdit = new QLineEdit(QStringLiteral("127.0.0.1"));
        IntDragValueWidget *portSpinBox = new IntDragValueWidget();
        QLineEdit *statusEdit = new QLineEdit();
        QCheckBox *flipYCheck = new QCheckBox(QStringLiteral("Flip Y"));

    private:
        QLabel *hostLabel = new QLabel(QStringLiteral("Host:"));
        QLabel *portLabel = new QLabel(QStringLiteral("Port:"));
        QLabel *statusLabel = new QLabel(QStringLiteral("Frame:"));
    };
}
