#pragma once

#include <QWidget>

class QLabel;
class QPushButton;

namespace Nodes
{
    class SpatialPannerDataModel;

    /** 空间音频节点内嵌面板：扬声器数读数 + 声源坐标读数 + 布局编辑按钮。 */
    class SpatialPannerPanel : public QWidget
    {
        Q_OBJECT
    public:
        explicit SpatialPannerPanel(SpatialPannerDataModel* model, QWidget* parent = nullptr);

        void setSpeakerCount(int n);
        void setSource(const QVector3D& position);

    private:
        SpatialPannerDataModel* m_model = nullptr;
        QLabel* m_countLabel = nullptr;
        QLabel* m_sourceLabel = nullptr;
        QPushButton* m_editButton = nullptr;
    };
}
