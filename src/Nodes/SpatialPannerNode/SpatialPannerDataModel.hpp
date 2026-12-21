#pragma once

#include "Common/DataTypes/NodeDataList.hpp"
#include "Common/BaseClass/AbstractDelegateModel.h"

#include <QtNodes/NodeDelegateModel>

#include <QJsonObject>
#include <QMetaType>
#include <QPointer>
#include <QThread>
#include <QVector3D>

#include "SpeakerLayout.hpp"
#include "SpeakerLayoutViewport.hpp"
#include "SpatialPannerWorker.hpp"
#include "SpatialPannerPanel.hpp"
#include "SpatialPannerDialog.hpp"

#include <memory>
#include <vector>

using QtNodes::NodeData;
using QtNodes::NodeDataType;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;

namespace Nodes
{
    /**
     * @brief 空间音频渲染节点（对象音频 / DBAP）。
     *
     * 输入：
     *   端口 0 = AUDIO（AudioData，单声道）
     *   端口 1 = POS（VariableData，float 列表 [x,y,z]，米）
     * 输出：端口 0..N-1，每路对应一只扬声器（AudioData，单声道），N = 扬声器数。
     *
     * 声源位置变化时重算 DBAP 增益向量并推给 worker；worker 用一阶平滑避免
     * 位置跳变造成咔哒声。扬声器布局在独立 Dialog 里编辑（3D 视口）。
     */
    class SpatialPannerDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(double smoothing READ smoothing WRITE setSmoothing NOTIFY smoothingChanged)
        Q_PROPERTY(double rolloff READ rolloff WRITE setRolloff NOTIFY rolloffChanged)
        Q_PROPERTY(double blur READ blur WRITE setBlur NOTIFY blurChanged)

        enum InputPort : PortIndex { AudioPort = 0, PositionPort = 1 };

    public:
        SpatialPannerDataModel()
            : m_nodePanel(new SpatialPannerPanel(this))
        {
            InPortCount = 2;
            OutPortCount = static_cast<unsigned int>(m_layout.count());
            CaptionVisible = true;
            Caption = QStringLiteral("Spatial Panner");
            WidgetEmbeddable = true;
            Resizable = false;
            PortEditable = false;

            qRegisterMetaType<std::vector<float>>("std::vector<float>");

            _worker = new SpatialPannerWorker();
            _workerThread = new QThread(this);
            _worker->moveToThread(_workerThread);

            connect(_workerThread, &QThread::started, this, [this]() {
                QMetaObject::invokeMethod(_worker, "initializeBuffers",
                                          Qt::QueuedConnection,
                                          Q_ARG(int, m_layout.count()));
                QMetaObject::invokeMethod(_worker, "startProcessing", Qt::QueuedConnection);
                pushGainsToWorker();
            });

            connect(&m_layout, &SpeakerLayout::layoutChanged, this, [this]() {
                syncOutputPorts();
                pushGainsToWorker();
                updateSourceView();
            });

            _workerThread->start();

            {
                NodeDelegateModel::ExternalBinding b;
                b.member = QStringLiteral("smoothing");
                AbstractDelegateModel::registerExternalBinding(
                    QStringLiteral("/smoothing"), this, b);
            }
        }

        ~SpatialPannerDataModel() override
        {
            if (m_dialog) {
                m_dialog->close();
                delete m_dialog;
                m_dialog = nullptr;
            }
            if (_workerThread && _workerThread->isRunning()) {
                _workerThread->quit();
                _workerThread->wait(3000);
            }
            if (_worker) {
                _worker->stopProcessing();
                if (!_workerThread || _workerThread->isFinished()) {
                    delete _worker;
                }
                _worker = nullptr;
            }
            m_nodePanel = nullptr;
        }

        QString portCaption(PortType portType, PortIndex portIndex) const override
        {
            if (portType == PortType::In) {
                switch (portIndex) {
                case AudioPort: return QStringLiteral("AUDIO");
                case PositionPort: return QStringLiteral("POS");
                default: break;
                }
            } else if (portIndex < static_cast<PortIndex>(m_layout.count())) {
                const Nodes::Speaker& sp = m_layout.speakers().at(static_cast<size_t>(portIndex));
                return sp.name.isEmpty() ? QStringLiteral("OUT%1").arg(portIndex + 1) : sp.name;
            }
            return {};
        }

        NodeDataType dataType(PortType portType, PortIndex portIndex) const override
        {
            Q_UNUSED(portIndex)
            if (portType == PortType::In) {
                return portIndex == AudioPort ? AudioData().type() : VariableData().type();
            }
            return AudioData().type();
        }

        std::shared_ptr<NodeData> outData(PortIndex const port) override
        {
            if (port >= static_cast<PortIndex>(_workerOutputs())) {
                return std::make_shared<AudioData>();
            }
            auto outputData = std::make_shared<AudioData>();
            auto buffer = _worker->getOutputBuffer(static_cast<int>(port));
            if (buffer) {
                outputData->setSharedAudioBuffer(buffer);
            }
            return outputData;
        }

        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            if (portIndex == AudioPort) {
                auto audio = std::dynamic_pointer_cast<AudioData>(data);
                std::shared_ptr<AudioTimestampRingQueue> buffer;
                if (audio && audio->isConnectedToSharedBuffer()) {
                    buffer = audio->getSharedAudioBuffer();
                }
                QMetaObject::invokeMethod(_worker, "setInputBuffer",
                                          Qt::QueuedConnection,
                                          Q_ARG(std::shared_ptr<AudioTimestampRingQueue>, buffer));
                return;
            }
            if (portIndex == PositionPort) {
                auto var = std::dynamic_pointer_cast<VariableData>(data);
                if (!var) {
                    return;
                }
                const QVector<float> xyz = var->asFloats(3);
                if (xyz.size() < 3) {
                    return;
                }
                applySourcePosition(QVector3D(xyz[0], xyz[1], xyz[2]));
            }
        }

        QWidget* embeddedWidget() override { return m_nodePanel; }

        // ---- 属性 / GUI 接口 -------------------------------------------------

        double smoothing() const { return m_smoothing; }
        void setSmoothing(double v)
        {
            m_smoothing = qBound(0.0, v, 1.0);
            pushGainsToWorker();
            Q_EMIT smoothingChanged(m_smoothing);
        }

        double rolloff() const { return m_layout.rolloffDb(); }
        void setRolloff(double db)
        {
            m_layout.setRolloffDb(db);
            pushGainsToWorker();
            Q_EMIT rolloffChanged(rolloff());
        }

        double blur() const { return m_layout.spatialBlur(); }
        void setBlur(double meters)
        {
            m_layout.setSpatialBlur(meters);
            pushGainsToWorker();
            Q_EMIT blurChanged(blur());
        }

        SpeakerLayout* layout() { return &m_layout; }
        QVector3D sourcePosition() const { return m_sourcePosition; }

        void detachViewport() { if (m_dialog) m_dialog->detachViewport(); }

        /** 打开独立布局编辑弹窗。 */
        Q_INVOKABLE void openEditor()
        {
            if (!m_dialog) {
                m_dialog = new SpatialPannerDialog(this);
            }
            m_dialog->show();
            m_dialog->raise();
            m_dialog->activateWindow();
        }

        /** Dialog 内手动测试声源位置（无 POS 输入连线时）。 */
        Q_INVOKABLE void setTestSourcePosition(QVector3D position)
        {
            applySourcePosition(position);
        }

        QJsonObject save() const override
        {
            QJsonObject modelJson = NodeDelegateModel::save();
            modelJson[QStringLiteral("layout")] = m_layout.toJson();
            QJsonArray src;
            src.append(double(m_sourcePosition.x()));
            src.append(double(m_sourcePosition.y()));
            src.append(double(m_sourcePosition.z()));
            modelJson[QStringLiteral("source")] = src;
            modelJson[QStringLiteral("smoothing")] = m_smoothing;
            return modelJson;
        }

        void load(const QJsonObject& p) override
        {
            NodeDelegateModel::load(p);
            if (p.contains(QStringLiteral("layout"))) {
                m_layout.fromJson(p.value(QStringLiteral("layout")).toObject());
            }
            const QJsonArray src = p.value(QStringLiteral("source")).toArray();
            if (src.size() >= 3) {
                m_sourcePosition = QVector3D(
                    float(src.at(0).toDouble()), float(src.at(1).toDouble()), float(src.at(2).toDouble()));
            }
            if (p.contains(QStringLiteral("smoothing"))) {
                m_smoothing = qBound(0.0, p.value(QStringLiteral("smoothing")).toDouble(0.35), 1.0);
            }
            OutPortCount = static_cast<unsigned int>(m_layout.count());
            if (_workerThread && _workerThread->isRunning()) {
                QMetaObject::invokeMethod(_worker, "initializeBuffers",
                                          Qt::QueuedConnection,
                                          Q_ARG(int, m_layout.count()));
            }
            pushGainsToWorker();
            updateSourceView();
            if (m_dialog) {
                m_dialog->refreshAll();
            }
        }

    signals:
        void smoothingChanged(double v);
        void rolloffChanged(double v);
        void blurChanged(double v);
        void outputCountChanged(int n);

    private:
        int _workerOutputs() const { return m_layout.count(); }

        /** 端口数跟随扬声器数变化（动态增删端口）。 */
        void syncOutputPorts()
        {
            const unsigned int target = static_cast<unsigned int>(m_layout.count());
            if (target == OutPortCount) {
                return;
            }
            if (target > OutPortCount) {
                const PortIndex a = static_cast<PortIndex>(OutPortCount);
                const PortIndex b = static_cast<PortIndex>(target - 1);
                Q_EMIT portsAboutToBeInserted(PortType::Out, a, b);
                OutPortCount = target;
                Q_EMIT portsInserted();
            } else {
                const PortIndex a = static_cast<PortIndex>(target);
                const PortIndex b = static_cast<PortIndex>(OutPortCount - 1);
                Q_EMIT portsAboutToBeDeleted(PortType::Out, a, b);
                OutPortCount = target;
                Q_EMIT portsDeleted();
            }
            QMetaObject::invokeMethod(_worker, "initializeBuffers",
                                      Qt::QueuedConnection,
                                      Q_ARG(int, m_layout.count()));
            Q_EMIT outputCountChanged(static_cast<int>(target));
            if (m_nodePanel) {
                m_nodePanel->setSpeakerCount(static_cast<int>(target));
            }
        }

        void pushGainsToWorker()
        {
            const QVector<float> gains = m_layout.computeGains(m_sourcePosition);
            std::vector<float> vec(gains.begin(), gains.end());
            QMetaObject::invokeMethod(_worker, "setGains",
                                      Qt::QueuedConnection,
                                      Q_ARG(std::vector<float>, vec),
                                      Q_ARG(double, m_smoothing));
        }

        void applySourcePosition(const QVector3D& position)
        {
            m_sourcePosition = position;
            pushGainsToWorker();
            QMetaObject::invokeMethod(_worker, "setSourcePosition",
                                      Qt::QueuedConnection,
                                      Q_ARG(double, double(position.x())),
                                      Q_ARG(double, double(position.y())),
                                      Q_ARG(double, double(position.z())));
            updateSourceView();
        }

        void updateSourceView()
        {
            if (m_dialog) {
                m_dialog->setSourcePosition(m_sourcePosition, true);
            }
            if (m_nodePanel) {
                m_nodePanel->setSource(m_sourcePosition);
            }
        }

        SpeakerLayout m_layout;
        QVector3D m_sourcePosition;
        double m_smoothing = 0.35;

        SpatialPannerWorker* _worker = nullptr;
        QThread* _workerThread = nullptr;
        QPointer<SpatialPannerPanel> m_nodePanel;
        QPointer<SpatialPannerDialog> m_dialog;
    };
}
