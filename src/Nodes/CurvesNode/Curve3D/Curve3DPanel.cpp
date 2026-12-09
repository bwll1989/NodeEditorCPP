#include "Curve3DPanel.hpp"

#include "Curve3DDataModel.hpp"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <cmath>

namespace Nodes
{
    Curve3DPanel::Curve3DPanel(Curve3DDataModel* model, QWidget* parent)
        : QWidget(parent)
        , m_model(model)
    {
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(4, 4, 4, 4);
        layout->setSpacing(3);

        // 大号时间读数（hh:mm:ss:zzz，随播放推进，上限为一个周期）
        m_timeReadout = new QTimeEdit(this);
        m_timeReadout->setDisplayFormat(QStringLiteral("hh:mm:ss:zzz"));
        m_timeReadout->setButtonSymbols(QAbstractSpinBox::NoButtons);
        m_timeReadout->setReadOnly(true);
        m_timeReadout->setAlignment(Qt::AlignCenter);
        QFont timeFont = m_timeReadout->font();
        timeFont.setBold(true);
        timeFont.setPointSize(8);
        m_timeReadout->setFont(timeFont);
        layout->addWidget(m_timeReadout);

        // 进度条：可拖拽定位播放头（播放时跟随移动）
        m_progressSlider = new QSlider(Qt::Horizontal, this);
        m_progressSlider->setRange(0, 10000);
        connect(m_progressSlider, &QSlider::valueChanged, this, [this](int v) {
            m_model->setProgress(v / 10000.0);   // slider int 0~10000 归一化为 0.0~1.0
        });
        layout->addWidget(m_progressSlider);

        auto* controlRow = new QHBoxLayout();
        m_playButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DPanel", "播放"), this);
        m_playButton->setCheckable(true);
        controlRow->addWidget(m_playButton);
        // 走带三分（2026-12-09 与 TimeLine 主界面一致）：播放/暂停 toggle + 独立停止（归零）
        auto* stopButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DPanel", "停止"), this);
        stopButton->setToolTip(QCoreApplication::translate("Nodes::Curve3DPanel", "停止并归零回起点"));
        controlRow->addWidget(stopButton);
        m_loopBox = new QCheckBox(QCoreApplication::translate("Nodes::Curve3DPanel", "循环"), this);
        controlRow->addWidget(m_loopBox);
        controlRow->addStretch();
        layout->addLayout(controlRow);

        auto* editRow = new QHBoxLayout();
        auto* editButton = new QPushButton(QCoreApplication::translate("Nodes::Curve3DPanel", "编辑曲线"), this);
        editButton->setToolTip(QCoreApplication::translate("Nodes::Curve3DPanel", "打开三维曲线编辑窗口"));
        editRow->addWidget(editButton, 1);
        layout->addLayout(editRow);

        connect(m_playButton, &QPushButton::toggled, m_model, &Curve3DDataModel::setPlay);
        connect(stopButton, &QPushButton::clicked, m_model, &Curve3DDataModel::stopAndReset);
        connect(m_loopBox, &QCheckBox::toggled, m_model, &Curve3DDataModel::setLoop);
        connect(editButton, &QPushButton::clicked, m_model, &Curve3DDataModel::openEditor);

        // 模型播放态变化 → 播放/暂停按钮勾选与文字（连线/OSC/同步源起停都经 playChanged）
        connect(m_model, &Curve3DDataModel::playChanged, this, [this](bool playing) {
            const QSignalBlocker blocker(m_playButton);
            m_playButton->setChecked(playing);
            m_playButton->setText(playing ? QCoreApplication::translate("Nodes::Curve3DPanel", "暂停") : QCoreApplication::translate("Nodes::Curve3DPanel", "播放"));
        });

        // 模型循环态变化 → 循环复选框（load / OSC / 弹窗复选框改动）
        connect(m_model, &Curve3DDataModel::loopChanged, this, [this](bool loop) {
            const QSignalBlocker blocker(m_loopBox);
            m_loopBox->setChecked(loop);
        });
    }

    void Curve3DPanel::setProgressView(double progress)
    {
        if (!m_progressSlider) {
            return;
        }
        const QSignalBlocker blocker(m_progressSlider);
        m_progressSlider->setValue(int(std::round(progress * 10000.0)));
    }

    void Curve3DPanel::setTimeView(double progress, double period)
    {
        if (!m_timeReadout) {
            return;
        }
        const qint64 ms = qint64(progress * period * 1000.0);
        const int clamped = int(qBound(qint64(0), ms, qint64(86399999)));
        const QSignalBlocker blocker(m_timeReadout);
        m_timeReadout->setTime(QTime(0, 0, 0).addMSecs(clamped));
    }
}
