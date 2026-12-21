#include "SpatialPannerPanel.hpp"
#include "SpatialPannerDataModel.hpp"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace Nodes
{
    SpatialPannerPanel::SpatialPannerPanel(SpatialPannerDataModel* model, QWidget* parent)
        : QWidget(parent)
        , m_model(model)
    {
        // Vertical layout: readouts on top, the edit button on its own row below.
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(6, 6, 6, 6);
        root->setSpacing(6);

        m_countLabel = new QLabel(QStringLiteral("SPK: 0"), this);
        m_sourceLabel = new QLabel(QStringLiteral("SRC: -"), this);
        m_editButton = new QPushButton(QCoreApplication::translate("Nodes::SpatialPannerPanel", "布局编辑"), this);
        m_editButton->setToolTip(QCoreApplication::translate("Nodes::SpatialPannerPanel", "打开扬声器布局编辑窗口"));

        auto* readoutRow = new QHBoxLayout();
        readoutRow->setSpacing(10);
        readoutRow->addWidget(m_countLabel);
        readoutRow->addWidget(m_sourceLabel);
        readoutRow->addStretch();
        root->addLayout(readoutRow);

        root->addWidget(m_editButton);

        connect(m_editButton, &QPushButton::clicked, this, [this]() {
            if (m_model) {
                m_model->openEditor();
            }
        });
    }

    void SpatialPannerPanel::setSpeakerCount(int n)
    {
        if (m_countLabel) {
            m_countLabel->setText(QStringLiteral("SPK: %1").arg(n));
        }
    }

    void SpatialPannerPanel::setSource(const QVector3D& position)
    {
        if (m_sourceLabel) {
            m_sourceLabel->setText(QStringLiteral("SRC: %1,%2,%3")
                                       .arg(position.x(), 0, 'f', 1)
                                       .arg(position.y(), 0, 'f', 1)
                                       .arg(position.z(), 0, 'f', 1));
        }
    }
}
