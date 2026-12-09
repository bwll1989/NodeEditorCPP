#ifndef ARTNETTIMECODEININTERFACE_H
#define ARTNETTIMECODEININTERFACE_H

#include <QWidget>
#include "Common/AppConfig/TimeCodeDefines.h"
#include <QLabel>
#include "Common/GUI/Elements/IntDragValueWidget/IntDragValueWidget.hpp"

namespace Nodes
{
    /**
     * @brief Art-Net 时间码解码节点 UI 面板
     * - 时间码显示 / 偏移 / 状态（数据来自 ArtnetService 的 ArtTimeCode 广播，无需设备选择）
     */
    class ArtnetTimeCodeDecoderInterface : public QWidget
    {
        Q_OBJECT

    public:
        explicit ArtnetTimeCodeDecoderInterface(QWidget *parent = nullptr);
        ~ArtnetTimeCodeDecoderInterface();

        QLabel *timeCodeLabel {nullptr};
        QLabel *timeCodeStatusLabel {nullptr};
        IntDragValueWidget *timeCodeOffsetSpinBox {nullptr};

    public slots:
        void setStatus(bool error, QString message);
        void setTimeStamp(TimeCodeFrame frame);
    };
}
#endif // ARTNETTIMECODEININTERFACE_H
