#include "Curve3DDialog.hpp"

#include "Curve3DDataModel.hpp"
#include "CurvePath.hpp"
#include "CurveViewport.hpp"
#include "FloatDragValueWidget/FloatDragValueWidget.hpp"
#include "IntDragValueWidget/IntDragValueWidget.hpp"

#include <QCheckBox>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QVBoxLayout>

namespace Nodes
{
    Curve3DDialog::Curve3DDialog(Curve3DDataModel* model)
        : QDialog(nullptr)
        , m_model(model)
    {
        // 独立顶层窗口（与 Curve 节点的编辑器一致：parent=nullptr + Qt::Window）。
        // 若以嵌入面板为父，QDialog 会贴着节点弹出并随主窗口联动，视觉上像内嵌在节点图里。
        setWindowFlags(Qt::Window | Qt::WindowCloseButtonHint);
        setWindowTitle(QCoreApplication::translate("Nodes::Curve3DDialog", "三维曲线编辑器 - Curve3D"));
        setAttribute(Qt::WA_DeleteOnClose, false);
        setAttribute(Qt::WA_QuitOnClose, false);
        resize(860, 560);

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(8, 8, 8, 8);
        layout->setSpacing(4);

        auto* tools = new QHBoxLayout();
        m_dialogPlayButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DDialog", "播放"), this);
        m_dialogPlayButton->setCheckable(true);
        m_dialogPlayButton->setChecked(m_model->play());
        if (m_model->play()) {
            m_dialogPlayButton->setText(QCoreApplication::translate("Nodes::Curve3DDialog", "暂停"));
        }
        // 走带三分（2026-12-09 与 TimeLine 主界面一致）：播放/暂停 toggle + 独立停止（归零）
        auto* stopButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DDialog", "停止"), this);
        stopButton->setToolTip(QCoreApplication::translate("Nodes::Curve3DDialog", "停止并归零回起点"));
        auto* addCurveButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DDialog", "+曲线"), this);
        addCurveButton->setToolTip(QCoreApplication::translate("Nodes::Curve3DDialog", "新增一条曲线（输出端口 +1）"));
        auto* removeCurveButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DDialog", "-曲线"), this);
        removeCurveButton->setToolTip(QCoreApplication::translate("Nodes::Curve3DDialog", "删除当前选中的曲线（至少保留一条）"));
        m_closedBox = new QCheckBox(QCoreApplication::translate("Nodes::Curve3DDialog", "闭合"), this);
        m_closedBox->setToolTip(QCoreApplication::translate("Nodes::Curve3DDialog", "闭合/开放当前选中的曲线"));
        auto* addButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DDialog", "添加点"), this);
        auto* removeButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DDialog", "删除点"), this);
        auto* frameButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DDialog", "适应视图"), this);
        auto* periodLabel = new QLabel(QCoreApplication::translate("Nodes::Curve3DDialog", "周期"), this);
        m_periodSpin = new FloatDragValueWidget(this);
        m_periodSpin->setRange(0.1, 3600.0);
        m_periodSpin->setDecimals(2);
        m_periodSpin->setSingleStep(0.1);
        m_periodSpin->setSuffix(QStringLiteral(" s"));
        m_periodSpin->setValue(m_model->period());
        auto* rateLabel = new QLabel(QCoreApplication::translate("Nodes::Curve3DDialog", "采样率"), this);
        m_rateSpin = new IntDragValueWidget(this);
        m_rateSpin->setRange(1, 100);
        m_rateSpin->setSuffix(QStringLiteral(" Hz"));
        m_rateSpin->setValue(m_model->sampleRate());
        tools->addWidget(m_dialogPlayButton);
        tools->addWidget(stopButton);
        tools->addWidget(addCurveButton);
        tools->addWidget(removeCurveButton);
        tools->addWidget(m_closedBox);
        tools->addWidget(addButton);
        tools->addWidget(removeButton);
        tools->addWidget(frameButton);
        tools->addStretch();
        tools->addWidget(periodLabel);
        tools->addWidget(m_periodSpin);
        tools->addWidget(rateLabel);
        tools->addWidget(m_rateSpin);
        layout->addLayout(tools);

        // 进度条：可拖拽定位播放头，随播放推进
        m_dialogSlider = new QSlider(Qt::Horizontal, this);
        m_dialogSlider->setRange(0, 10000);
        connect(m_dialogSlider, &QSlider::valueChanged, this, [this](int v) {
            m_model->setProgress(v / 10000.0);   // slider int 0~10000 归一化为 0.0~1.0
        });
        layout->addWidget(m_dialogSlider);

        // 点编辑行（紧凑单行，置于视口上方）：当前选中点的 X / Y / Z
        auto* pointRow = new QHBoxLayout();
        pointRow->setSpacing(4);
        m_pointLabel = new QLabel(this);
        m_pointLabel->setFixedHeight(22);
        auto makeAxisEditor = [this](const QString& suffix) {
            auto* editor = new FloatDragValueWidget(this);
            editor->setRange(-10000.0, 10000.0);
            editor->setDecimals(3);
            editor->setSingleStep(0.01);
            editor->setSuffix(suffix);
            return editor;
        };
        m_x = makeAxisEditor(QStringLiteral("X"));
        m_y = makeAxisEditor(QStringLiteral("Y"));
        m_z = makeAxisEditor(QStringLiteral("Z"));
        m_x->setFixedHeight(22);
        m_y->setFixedHeight(22);
        m_z->setFixedHeight(22);
        pointRow->addWidget(m_pointLabel);
        pointRow->addWidget(m_x, 1);
        pointRow->addWidget(m_y, 1);
        pointRow->addWidget(m_z, 1);
        layout->addLayout(pointRow);

        // 三维编辑视口占满主体（曲线列表为视口内嵌图例，点击行/曲线切换编辑目标）
        m_editViewport = new CurveViewport(this);
        m_editViewport->setPaths(m_model->paths());
        m_editViewport->setActiveIndex(m_model->activeCurve());
        m_editViewport->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        m_editViewport->setMinimumHeight(340);
        layout->addWidget(m_editViewport, 1);

        // 编辑器内点击图例/曲线切换选中 → 同步编辑目标（同 Curve1D 信号闭环）
        connect(m_editViewport, &CurveViewport::activeIndexChanged,
                m_model, &Curve3DDataModel::setActiveCurve);
        connect(addCurveButton, &QPushButton::clicked, m_model, &Curve3DDataModel::addCurve);
        connect(removeCurveButton, &QPushButton::clicked, m_model, [this] {
            m_model->removeCurve(m_model->activeCurve());
        });

        connect(addButton, &QPushButton::clicked, m_model, [this] {
            CurvePath* path = m_model->activePath();
            if (!path) {
                return;
            }
            const QVector3D last = path->points().isEmpty() ? QVector3D() : path->points().last();
            path->addPoint(last + QVector3D(0.5f, 0.5f, 0.0f));
        });
        connect(removeButton, &QPushButton::clicked, m_model, [this] {
            CurvePath* path = m_model->activePath();
            if (path) {
                path->removePoint(path->selectedIndex());
            }
        });
        connect(frameButton, &QPushButton::clicked, this, [this] { fitView(false); });
        connect(m_closedBox, &QCheckBox::toggled, m_model, &Curve3DDataModel::setClosed);
        connect(m_periodSpin, &FloatDragValueWidget::valueChanged,
                m_model, &Curve3DDataModel::setPeriod);
        connect(m_dialogPlayButton, &QPushButton::toggled, m_model, &Curve3DDataModel::setPlay);
        connect(stopButton, &QPushButton::clicked, m_model, &Curve3DDataModel::stopAndReset);
        connect(m_rateSpin, &IntDragValueWidget::valueChanged,
                m_model, &Curve3DDataModel::setSampleRate);

        // 三轴编辑：直接写回选中点的 x / y / z
        const auto editAxis = [this] {
            CurvePath* path = m_model->activePath();
            const int index = path ? path->selectedIndex() : -1;
            if (index < 0 || !m_x || !m_y || !m_z) {
                return;
            }
            path->setPoint(index, QVector3D(float(m_x->value()), float(m_y->value()), float(m_z->value())));
        };
        connect(m_x, &FloatDragValueWidget::valueChanged, m_model, editAxis);
        connect(m_y, &FloatDragValueWidget::valueChanged, m_model, editAxis);
        connect(m_z, &FloatDragValueWidget::valueChanged, m_model, editAxis);

        // 模型播放态变化 → 工具行播放/暂停按钮（面板按钮的镜像，OSC/连线/同步源均经 playChanged）
        connect(m_model, &Curve3DDataModel::playChanged, this, [this](bool playing) {
            const QSignalBlocker blocker(m_dialogPlayButton);
            m_dialogPlayButton->setChecked(playing);
            m_dialogPlayButton->setText(playing ? QCoreApplication::translate("Nodes::Curve3DDialog", "暂停") : QCoreApplication::translate("Nodes::Curve3DDialog", "播放"));
        });

        syncCurves();
        syncClosedBox();
        fitView(true);
        syncPointEditors();
    }

    void Curve3DDialog::syncCurves()
    {
        if (!m_editViewport) {
            return;
        }
        m_editViewport->setPaths(m_model->paths());
        m_editViewport->setActiveIndex(m_model->activeCurve());
    }

    void Curve3DDialog::syncClosedBox()
    {
        if (!m_closedBox) {
            return;
        }
        CurvePath* path = m_model->activePath();
        const QSignalBlocker blocker(m_closedBox);
        m_closedBox->setChecked(path ? path->isClosed() : false);
    }

    void Curve3DDialog::syncPointEditors()
    {
        if (!m_x || !m_y || !m_z) {
            return;
        }
        CurvePath* path = m_model->activePath();
        const int index = path ? path->selectedIndex() : -1;
        const bool enabled = index >= 0 && path && index < path->points().size();
        m_x->setEnabled(enabled);
        m_y->setEnabled(enabled);
        m_z->setEnabled(enabled);
        if (m_pointLabel) {
            m_pointLabel->setText(enabled
                ? QCoreApplication::translate("Nodes::Curve3DDialog", "点 %1").arg(index + 1)
                : QCoreApplication::translate("Nodes::Curve3DDialog", "未选择"));
        }
        if (!enabled) {
            return;
        }
        const QVector3D point = path->points().at(index);
        const QSignalBlocker blockX(m_x);
        const QSignalBlocker blockY(m_y);
        const QSignalBlocker blockZ(m_z);
        m_x->setValue(point.x());
        m_y->setValue(point.y());
        m_z->setValue(point.z());
    }

    void Curve3DDialog::setProgressView(double progress)
    {
        if (!m_dialogSlider) {
            return;
        }
        const QSignalBlocker blocker(m_dialogSlider);
        m_dialogSlider->setValue(int(std::round(progress * 10000.0)));
    }

    void Curve3DDialog::setPeriodView(double period)
    {
        if (m_periodSpin) {
            const QSignalBlocker blocker(m_periodSpin);
            m_periodSpin->setValue(period);
        }
    }

    void Curve3DDialog::setRateView(int rate)
    {
        if (!m_rateSpin) {
            return;
        }
        const QSignalBlocker blocker(m_rateSpin);
        m_rateSpin->setValue(rate);
    }

    void Curve3DDialog::setPlaybackFraction(double fraction)
    {
        if (m_editViewport) {
            m_editViewport->setPlaybackFraction(fraction);
        }
    }

    void Curve3DDialog::fitView(bool resetAngles)
    {
        if (m_editViewport) {
            m_editViewport->frameAll(resetAngles);
        }
    }

    void Curve3DDialog::detachViewport()
    {
        if (m_editViewport) {
            m_editViewport->setPath(nullptr);
        }
    }
}
