//
// Created by Administrator on 2023/12/13.
//

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QSlider>

#include "QWidget"
#include "QLabel"
#include "QLayout"
#include "QPushButton"
#include <QFileDialog>  // 新增文件对话框支持

#include "Elements/SelectorComboBox/SelectorComboBox.hpp"
#include "Common/GUI/Elements/FloatDragValueWidget/FloatDragValueWidget.hpp"
#include <QCoreApplication>
/// The model dictates the number of inputs and outputs for the Node.
/// In this example it has no logic.
///
namespace Nodes
{
    class VideoDecoderInterface: public QWidget{
    public:
        /*构造
         *
         */
        explicit VideoDecoderInterface(QWidget *parent = nullptr) {
            main_layout = new QGridLayout(this);  // 正确初始化网格布局




            main_layout->addWidget(fileSelectComboBox, 0, 0,2,2);
            playButton->setCheckable(true);
            // 走带三分（2026-12-09 与 TimeLine 主界面一致）：播放/暂停 toggle + 独立停止（归零）
            main_layout->addWidget(playButton, 2, 0, 1, 1);
            stopButton->setToolTip(QCoreApplication::translate("Nodes::VideoDecoderInterface", "停止并归零回起点"));
            main_layout->addWidget(stopButton, 2, 1, 1, 1);

            // 进度条和时间显示
            progressSlider->setOrientation(Qt::Horizontal);
            progressSlider->setRange(0, 1000); // 精度 0.1%
            main_layout->addWidget(progressSlider, 3, 0, 1, 2);
            
            timeLabel->setAlignment(Qt::AlignCenter);
            timeLabel->setText("00:00 / 00:00");
            main_layout->addWidget(timeLabel, 4, 0, 1, 2);

            main_layout->addWidget(loopCheckBox, 5, 0,1,1);

            main_layout->addWidget(volumeSlider, 5, 1,1,1);

            main_layout->setContentsMargins(4,2,4,4);
            volumeSlider->setRange(-40, 20);
            volumeSlider->setValue(0);
            volumeSlider->setSingleStep(0.5);
            volumeSlider->setSuffix(" dB");
            main_layout->addItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding), 6, 0, 1, 2);
            main_layout->setRowStretch(6, 1);
            this->setLayout(main_layout);
            this->setMinimumSize(QSize(200,50));

        }

    public:
        // 修正后的成员变量
        QGridLayout *main_layout;  // 统一使用网格布局
        SelectorComboBox *fileSelectComboBox = new SelectorComboBox(MediaLibrary::Category::Video,this);
        QPushButton *playButton=new QPushButton(QCoreApplication::translate("Nodes::VideoDecoderInterface", "播放"));
        QPushButton *stopButton = new QPushButton(QCoreApplication::translate("Nodes::VideoDecoderInterface", "停止")); ///< 独立停止：归零回起点（走带三分）
        QSlider *progressSlider = new QSlider(this);
        QLabel *timeLabel = new QLabel(this);
        FloatDragValueWidget *volumeSlider = new FloatDragValueWidget(this);
        QCheckBox *loopCheckBox = new QCheckBox(QCoreApplication::translate("Nodes::VideoDecoderInterface", "循环"));

    };
}


