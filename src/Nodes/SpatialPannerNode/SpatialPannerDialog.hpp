#pragma once

#include <QDialog>
#include <QVector3D>

class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QVBoxLayout;
class QHBoxLayout;

class SpeakerLayoutViewport;

namespace Nodes
{
    class SpatialPannerDataModel;

    /** 独立扬声器布局编辑窗口：3D 视口 + 工具 + DBAP 参数 + 坐标编辑 + 声源测试。 */
    class SpatialPannerDialog : public QDialog
    {
        Q_OBJECT
    public:
        explicit SpatialPannerDialog(SpatialPannerDataModel* model, QWidget* parent = nullptr);
        ~SpatialPannerDialog() override;

        void detachViewport();
        void setSourcePosition(const QVector3D& position, bool visible);
        void refreshAll();

    private slots:
        void onAddSpeaker();
        void onRemoveSpeaker();
        void onFrameAll();
        void onPresetRing();
        void onPreset51();
        void onPreset71();
        void onSelectionChanged(int index);
        void onLayoutChanged();
        void onSpeakerEdited();
        void onSourceEdited();
        void onParamsEdited();

    private:
        QDoubleSpinBox* makeSpin(double min, double max, double step, QWidget* parent);

        SpatialPannerDataModel* m_model = nullptr;
        SpeakerLayoutViewport* m_viewport = nullptr;
        QDoubleSpinBox* m_xSpin = nullptr;
        QDoubleSpinBox* m_ySpin = nullptr;
        QDoubleSpinBox* m_zSpin = nullptr;
        QDoubleSpinBox* m_sxSpin = nullptr;
        QDoubleSpinBox* m_sySpin = nullptr;
        QDoubleSpinBox* m_szSpin = nullptr;
        QDoubleSpinBox* m_rolloffSpin = nullptr;
        QDoubleSpinBox* m_blurSpin = nullptr;
        QDoubleSpinBox* m_smoothSpin = nullptr;
        QCheckBox* m_raysBox = nullptr;
        QLabel* m_infoLabel = nullptr;
        bool m_updating = false;
    };
}
