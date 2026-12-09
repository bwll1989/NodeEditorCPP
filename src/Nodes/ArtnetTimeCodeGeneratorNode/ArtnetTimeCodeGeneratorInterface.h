#ifndef ARTNETTIMECODEOUTINTERFACE_H
#define ARTNETTIMECODEOUTINTERFACE_H

#include <QWidget>
#include "Common/AppConfig/TimeCodeDefines.h"
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include "Common/GUI/Elements/IntDragValueWidget/IntDragValueWidget.hpp"

namespace Nodes
{
    /**
     * @brief Art-Net 时间码生成节点 UI 面板
     * - 显示当前时间码与状态
     * - 目标 IP / 时间码类型（Art-Net 仅 4 种）/ 帧偏移 / 启停 / 归零
     */
    class ArtnetTimeCodeGeneratorInterface : public QWidget
    {
        Q_OBJECT

    public:
        explicit ArtnetTimeCodeGeneratorInterface(QWidget *parent = nullptr);
        ~ArtnetTimeCodeGeneratorInterface();

        QLabel *timeCodeLabel {nullptr};
        QLabel *timeCodeStatusLabel {nullptr};
        IntDragValueWidget *timeCodeOffsetSpinBox {nullptr};
        QComboBox *timeCodeTypeComboBox {nullptr};
        QLineEdit *targetHostEdit {nullptr};
        QPushButton *startButton {nullptr};
        QPushButton *resetButton {nullptr};

        void setRunningChecked(bool running);

        QStringList timecodeTypeLabels() const;
        QString timecodeTypeToLabel(TimeCodeType type) const;
        TimeCodeType timecodeTypeFromLabel(const QString& label, TimeCodeType defaultType = TimeCodeType::PAL) const;

    signals:
        /** @brief 启停切换（checkable 按钮 / 外部同步） */
        void runningToggled(bool running);
        /** @brief 请求时间码归零 */
        void resetRequested();
        void timeCodeTypeChanged(TimeCodeType type);
        /** @brief 目标地址编辑提交（回车/失焦） */
        void targetHostChanged(const QString &host);

    public slots:
        void setStatus(bool error, QString message);
        void setTimeStamp(TimeCodeFrame frame);
    };
}
#endif // ARTNETTIMECODEOUTINTERFACE_H
