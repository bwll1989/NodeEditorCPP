#include "SpatialPannerDialog.hpp"
#include "SpatialPannerDataModel.hpp"
#include "SpeakerLayout.hpp"
#include "SpeakerLayoutViewport.hpp"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace Nodes
{
    SpatialPannerDialog::SpatialPannerDialog(SpatialPannerDataModel* model, QWidget* parent)
        : QDialog(parent)
        , m_model(model)
    {
        setWindowFlags(Qt::Window | Qt::WindowCloseButtonHint);
        setWindowTitle(QCoreApplication::translate("Nodes::SpatialPannerDialog", "空间音频布局编辑 - Spatial Panner"));
        setAttribute(Qt::WA_DeleteOnClose, false);
        setAttribute(Qt::WA_QuitOnClose, false);
        resize(900, 620);

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(8, 8, 8, 8);
        root->setSpacing(4);

        // ---- 工具行 ----
        auto* tools = new QHBoxLayout();
        auto* addBtn = new QPushButton(QCoreApplication::translate("Nodes::SpatialPannerDialog", "+ 扬声器"), this);
        auto* delBtn = new QPushButton(QCoreApplication::translate("Nodes::SpatialPannerDialog", "- 删除选中"), this);
        auto* frameBtn = new QPushButton(QCoreApplication::translate("Nodes::SpatialPannerDialog", "适应视图"), this);
        auto* ringBtn = new QPushButton(QCoreApplication::translate("Nodes::SpatialPannerDialog", "预设: 环绕8"), this);
        auto* p51Btn = new QPushButton(QCoreApplication::translate("Nodes::SpatialPannerDialog", "预设: 5.1"), this);
        auto* p71Btn = new QPushButton(QCoreApplication::translate("Nodes::SpatialPannerDialog", "预设: 7.1.4"), this);
        m_raysBox = new QCheckBox(QCoreApplication::translate("Nodes::SpatialPannerDialog", "显示声源射线"), this);
        m_raysBox->setChecked(true);
        tools->addWidget(addBtn);
        tools->addWidget(delBtn);
        tools->addWidget(frameBtn);
        tools->addWidget(ringBtn);
        tools->addWidget(p51Btn);
        tools->addWidget(p71Btn);
        tools->addStretch();
        tools->addWidget(m_raysBox);
        root->addLayout(tools);

        // ---- 视口 ----
        m_viewport = new SpeakerLayoutViewport(this);
        m_viewport->setMinimumSize(500, 380);
        if (m_model) {
            m_viewport->setLayout(m_model->layout());
            connect(m_model->layout(), &SpeakerLayout::selectionChanged,
                    this, &SpatialPannerDialog::onSelectionChanged);
            connect(m_model->layout(), &SpeakerLayout::layoutChanged,
                    this, &SpatialPannerDialog::onLayoutChanged);
        }
        root->addWidget(m_viewport, 1);

        // ---- 下方控制区（三列）----
        auto* bottom = new QHBoxLayout();

        // 选中扬声器坐标
        auto* spkGroup = new QGroupBox(QCoreApplication::translate("Nodes::SpatialPannerDialog", "选中扬声器坐标 (m)"), this);
        auto* spkForm = new QFormLayout(spkGroup);
        m_xSpin = makeSpin(-100.0, 100.0, 0.05, spkGroup);
        m_ySpin = makeSpin(-100.0, 100.0, 0.05, spkGroup);
        m_zSpin = makeSpin(-100.0, 100.0, 0.05, spkGroup);
        spkForm->addRow(QStringLiteral("X"), m_xSpin);
        spkForm->addRow(QStringLiteral("Y"), m_ySpin);
        spkForm->addRow(QStringLiteral("Z"), m_zSpin);
        bottom->addWidget(spkGroup);

        // 声源手动测试坐标
        auto* srcGroup = new QGroupBox(QCoreApplication::translate("Nodes::SpatialPannerDialog", "声源位置测试 (m)"), this);
        auto* srcForm = new QFormLayout(srcGroup);
        m_sxSpin = makeSpin(-100.0, 100.0, 0.05, srcGroup);
        m_sySpin = makeSpin(-100.0, 100.0, 0.05, srcGroup);
        m_szSpin = makeSpin(-100.0, 100.0, 0.05, srcGroup);
        srcForm->addRow(QStringLiteral("X"), m_sxSpin);
        srcForm->addRow(QStringLiteral("Y"), m_sySpin);
        srcForm->addRow(QStringLiteral("Z"), m_szSpin);
        bottom->addWidget(srcGroup);

        // DBAP 参数
        auto* paramGroup = new QGroupBox(QCoreApplication::translate("Nodes::SpatialPannerDialog", "DBAP 参数"), this);
        auto* paramForm = new QFormLayout(paramGroup);
        m_rolloffSpin = makeSpin(0.0, 48.0, 0.5, paramGroup);
        m_blurSpin = makeSpin(0.0, 10.0, 0.05, paramGroup);
        m_smoothSpin = makeSpin(0.0, 1.0, 0.05, paramGroup);
        m_rolloffSpin->setSuffix(QStringLiteral(" dB"));
        m_blurSpin->setSuffix(QStringLiteral(" m"));
        paramForm->addRow(QStringLiteral("Rolloff"), m_rolloffSpin);
        paramForm->addRow(QStringLiteral("Blur"), m_blurSpin);
        paramForm->addRow(QStringLiteral("Smoothing"), m_smoothSpin);
        bottom->addWidget(paramGroup);

        root->addLayout(bottom);

        m_infoLabel = new QLabel(QStringLiteral(""), this);
        root->addWidget(m_infoLabel);

        // ---- 信号 ----
        connect(addBtn, &QPushButton::clicked, this, &SpatialPannerDialog::onAddSpeaker);
        connect(delBtn, &QPushButton::clicked, this, &SpatialPannerDialog::onRemoveSpeaker);
        connect(frameBtn, &QPushButton::clicked, this, &SpatialPannerDialog::onFrameAll);
        connect(ringBtn, &QPushButton::clicked, this, &SpatialPannerDialog::onPresetRing);
        connect(p51Btn, &QPushButton::clicked, this, &SpatialPannerDialog::onPreset51);
        connect(p71Btn, &QPushButton::clicked, this, &SpatialPannerDialog::onPreset71);
        connect(m_raysBox, &QCheckBox::toggled, m_viewport, &SpeakerLayoutViewport::setShowRays);

        connect(m_xSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onSpeakerEdited);
        connect(m_ySpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onSpeakerEdited);
        connect(m_zSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onSpeakerEdited);
        connect(m_sxSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onSourceEdited);
        connect(m_sySpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onSourceEdited);
        connect(m_szSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onSourceEdited);
        connect(m_rolloffSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onParamsEdited);
        connect(m_blurSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onParamsEdited);
        connect(m_smoothSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &SpatialPannerDialog::onParamsEdited);

        refreshAll();
        m_viewport->frameAll(true);
    }

    SpatialPannerDialog::~SpatialPannerDialog() = default;

    QDoubleSpinBox* SpatialPannerDialog::makeSpin(double min, double max, double step, QWidget* parent)
    {
        auto* spin = new QDoubleSpinBox(parent);
        spin->setRange(min, max);
        spin->setSingleStep(step);
        spin->setDecimals(3);
        return spin;
    }

    void SpatialPannerDialog::detachViewport()
    {
        if (m_viewport) {
            m_viewport->setLayout(nullptr);
        }
    }

    void SpatialPannerDialog::setSourcePosition(const QVector3D& position, bool visible)
    {
        if (!m_viewport) {
            return;
        }
        m_viewport->setSourcePosition(position, visible);
        const QSignalBlocker bx(m_sxSpin);
        const QSignalBlocker by(m_sySpin);
        const QSignalBlocker bz(m_szSpin);
        m_sxSpin->setValue(position.x());
        m_sySpin->setValue(position.y());
        m_szSpin->setValue(position.z());
    }

    void SpatialPannerDialog::refreshAll()
    {
        if (!m_model) {
            return;
        }
        SpeakerLayout* layout = m_model->layout();
        {
            const QSignalBlocker br(m_rolloffSpin);
            const QSignalBlocker bb(m_blurSpin);
            const QSignalBlocker bs(m_smoothSpin);
            m_rolloffSpin->setValue(layout->rolloffDb());
            m_blurSpin->setValue(layout->spatialBlur());
            m_smoothSpin->setValue(m_model->smoothing());
        }
        onSelectionChanged(layout->selectedIndex());
        setSourcePosition(m_model->sourcePosition(), true);
        if (m_infoLabel) {
            m_infoLabel->setText(QCoreApplication::translate("Nodes::SpatialPannerDialog", "扬声器 %1 只 | 拖动视口中的扬声器调整位置，双击地面新增，Delete 删除")
                                     .arg(layout->count()));
        }
    }

    void SpatialPannerDialog::onAddSpeaker()
    {
        if (!m_model) return;
        // 在环绕阵列的下一个角度位置添加
        SpeakerLayout* layout = m_model->layout();
        const int n = layout->count();
        const double angle = 2.0 * 3.14159265358979323846 * n / qMax(1, n + 1);
        layout->addSpeaker(QVector3D(4.0f * float(std::cos(angle)),
                                     4.0f * float(std::sin(angle)), 1.2f));
        m_viewport->frameAll(false);
    }

    void SpatialPannerDialog::onRemoveSpeaker()
    {
        if (!m_model) return;
        m_model->detachViewport();
        m_model->layout()->removeSpeaker(m_model->layout()->selectedIndex());
        m_viewport->setLayout(m_model->layout());
    }

    void SpatialPannerDialog::onFrameAll()
    {
        m_viewport->frameAll(false);
    }

    void SpatialPannerDialog::onPresetRing()
    {
        if (!m_model) return;
        m_model->layout()->resetToDefault();
        m_viewport->setLayout(m_model->layout());
        m_viewport->frameAll(true);
    }

    void SpatialPannerDialog::onPreset51()
    {
        if (!m_model) return;
        SpeakerLayout* layout = m_model->layout();
        layout->clear();
        // 5.1：L/R/C/Ls/Rs + LFE（高度 1.2，LFE 置 0.4）
        layout->addSpeaker(QVector3D(-3.0f, 4.0f, 1.2f));
        layout->addSpeaker(QVector3D(3.0f, 4.0f, 1.2f));
        layout->addSpeaker(QVector3D(0.0f, 4.2f, 1.2f));
        layout->addSpeaker(QVector3D(-4.0f, -3.0f, 1.2f));
        layout->addSpeaker(QVector3D(4.0f, -3.0f, 1.2f));
        layout->addSpeaker(QVector3D(-3.0f, 3.5f, 0.4f));
        m_viewport->setLayout(m_model->layout());
        m_viewport->frameAll(true);
    }

    void SpatialPannerDialog::onPreset71()
    {
        if (!m_model) return;
        SpeakerLayout* layout = m_model->layout();
        layout->clear();
        // 7.1.4：7 地面 + 4 顶置（共 11 只）
        const float gx[7] = { -3, 3, 0, -2, 2, -5, 5 };
        const float gy[7] = { 4, 4, 4.2f, -1, -1, -3, -3 };
        for (int i = 0; i < 7; ++i) {
            layout->addSpeaker(QVector3D(gx[i], gy[i], 1.2f));
        }
        const float tx[4] = { -2, 2, -2, 2 };
        const float ty[4] = { 2.5f, 2.5f, -2.5f, -2.5f };
        for (int i = 0; i < 4; ++i) {
            layout->addSpeaker(QVector3D(tx[i], ty[i], 4.5f));
        }
        m_viewport->setLayout(m_model->layout());
        m_viewport->frameAll(true);
    }

    void SpatialPannerDialog::onSelectionChanged(int index)
    {
        if (!m_model) return;
        const SpeakerLayout* layout = m_model->layout();
        const bool valid = index >= 0 && index < layout->count();
        const QSignalBlocker bx(m_xSpin);
        const QSignalBlocker by(m_ySpin);
        const QSignalBlocker bz(m_zSpin);
        if (valid) {
            const QVector3D p = layout->speakers().at(static_cast<size_t>(index)).position;
            m_xSpin->setValue(p.x());
            m_ySpin->setValue(p.y());
            m_zSpin->setValue(p.z());
            m_xSpin->setEnabled(true);
            m_ySpin->setEnabled(true);
            m_zSpin->setEnabled(true);
        } else {
            m_xSpin->setEnabled(false);
            m_ySpin->setEnabled(false);
            m_zSpin->setEnabled(false);
        }
    }

    void SpatialPannerDialog::onLayoutChanged()
    {
        if (m_infoLabel && m_model) {
            m_infoLabel->setText(QCoreApplication::translate("Nodes::SpatialPannerDialog", "扬声器 %1 只 | 增益 Σg²=1（等功率）")
                                     .arg(m_model->layout()->count()));
        }
        if (!m_updating) {
            onSelectionChanged(m_model ? m_model->layout()->selectedIndex() : -1);
        }
    }

    void SpatialPannerDialog::onSpeakerEdited()
    {
        if (!m_model || m_updating) return;
        const int index = m_model->layout()->selectedIndex();
        if (index < 0) return;
        m_updating = true;
        m_model->layout()->setSpeakerPosition(index, QVector3D(
            float(m_xSpin->value()), float(m_ySpin->value()), float(m_zSpin->value())));
        m_updating = false;
    }

    void SpatialPannerDialog::onSourceEdited()
    {
        if (!m_model) return;
        const QVector3D p(float(m_sxSpin->value()), float(m_sySpin->value()), float(m_szSpin->value()));
        m_model->setTestSourcePosition(p);
    }

    void SpatialPannerDialog::onParamsEdited()
    {
        if (!m_model || m_updating) return;
        m_updating = true;
        m_model->setRolloff(m_rolloffSpin->value());
        m_model->setBlur(m_blurSpin->value());
        m_model->setSmoothing(m_smoothSpin->value());
        m_updating = false;
    }
}
