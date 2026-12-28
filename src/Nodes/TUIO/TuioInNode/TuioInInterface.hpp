#pragma once
//
// Created by WuBin on 2026/12/28.
//
// Embedded widget for the TUIO In node: UDP port, y-flip toggle and a live
// one-line frame summary. Layout mirrors OscInInterface.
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
    class TuioInInterface : public QWidget {
        Q_OBJECT
    public:
        explicit TuioInInterface(QWidget *parent = nullptr)
        {
            main_layout = new QGridLayout(this);
            main_layout->setContentsMargins(0, 0, 0, 0);
            main_layout->setSpacing(6);

            portSpinBox->setRange(0, 65535);
            portSpinBox->setValue(3333);
            statusEdit->setReadOnly(true);
            statusEdit->setPlaceholderText(QStringLiteral("waiting for TUIO frames"));

            main_layout->addWidget(portLabel, 0, 0);
            main_layout->addWidget(portSpinBox, 0, 1);
            main_layout->addWidget(flipYCheck, 1, 1);
            main_layout->addWidget(statusLabel, 2, 0);
            main_layout->addWidget(statusEdit, 2, 1);
            main_layout->addItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding), 3, 0, 1, 2);
            main_layout->setRowStretch(3, 1);
            main_layout->setColumnStretch(0, 1);
            main_layout->setColumnStretch(1, 2);

            connect(portSpinBox, &IntDragValueWidget::valueChanged,
                    this, [this]() { emit portChanged(portSpinBox->value()); });
            connect(flipYCheck, &QCheckBox::toggled,
                    this, &TuioInInterface::flipYChanged);
            setLayout(main_layout);
        }

        void setStatus(const QString &text) { statusEdit->setText(text); }

    signals:
        void portChanged(const int &port);
        void flipYChanged(bool flip);

    public:
        QGridLayout *main_layout = nullptr;
        IntDragValueWidget *portSpinBox = new IntDragValueWidget();
        QLineEdit *statusEdit = new QLineEdit();
        QCheckBox *flipYCheck = new QCheckBox(QStringLiteral("Flip Y"));

    private:
        QLabel *portLabel = new QLabel(QStringLiteral("Port:"));
        QLabel *statusLabel = new QLabel(QStringLiteral("Frame:"));
    };
}
