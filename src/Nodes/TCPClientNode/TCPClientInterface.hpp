//
// Created by Administrator on 2023/12/13.
//

#include "QWidget"
#include "QLabel"
#include "QLayout"
#include "QPushButton"
#include "QComboBox"
#include "QSpinBox"
#include "QLineEdit"
#include "QComboBox"
#include "Common/GUI/Elements/IntDragValueWidget/IntDragValueWidget.hpp"
#include <QSpacerItem>
#include <QCoreApplication>
using namespace std;

namespace Nodes
{
    class TCPClientInterface: public QWidget{
    public:
        explicit TCPClientInterface(QWidget *parent = nullptr){

            portSpinBox->setRange(0,65535);
            portSpinBox->setValue(2001);

            main_layout->setContentsMargins(0, 0, 0, 0);
            main_layout->setSpacing(6);
            main_layout->setColumnStretch(0, 1);
            main_layout->setColumnStretch(1, 2);

            main_layout->addWidget(hostLabel, 0, 0);
            main_layout->addWidget(hostEdit, 0, 1);
            main_layout->addWidget(portLabel, 1, 0);
            main_layout->addWidget(portSpinBox, 1, 1);
            main_layout->addWidget(valueLabel, 2, 0);
            main_layout->addWidget(valueEdit, 2, 1);
            main_layout->addWidget(format, 3, 0, 1, 2);
            main_layout->addWidget(statusButton, 4, 0, 1, 2);
            statusButton->setFlat(true);
            statusButton->setCheckable(true);
            statusButton->setEnabled(false);
            statusButton->setStyleSheet("color: red; font-weight: bold;");
            main_layout->addWidget(send, 5, 0, 1, 2);
            main_layout->addItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding), 6, 0, 1, 2);
            main_layout->setRowStretch(6, 1);
            format->addItem("HEX");
            format->addItem("UTF-8");
            format->addItem("ASCII");
            this->setLayout(main_layout);
        }
    public:
        QGridLayout *main_layout=new QGridLayout(this);
        QLineEdit* valueEdit=new QLineEdit();
        IntDragValueWidget* portSpinBox=new IntDragValueWidget();
        QLineEdit* hostEdit=new QLineEdit("127.0.0.1");
        QPushButton* send=new QPushButton(QStringLiteral("Send"));
        QComboBox* format=new QComboBox();
        QPushButton* statusButton=new QPushButton(QStringLiteral("Disconnect"));
    private:
        QLabel *hostLabel=new QLabel(QStringLiteral("Host:"));
        QLabel *portLabel=new QLabel(QStringLiteral("Port:"));
        QLabel *valueLabel=new QLabel(QStringLiteral("Value:"));

    };
}
