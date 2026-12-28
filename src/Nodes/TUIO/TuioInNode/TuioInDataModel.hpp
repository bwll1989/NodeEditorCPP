#pragma once

// Created by WuBin on 2026/12/28.
//
// TUIO In node — receives TUIO 1.1 cursor/object/blob streams over UDP
// (default port 3333) through the TUIO11_CPP reference implementation and
// republishes them as VariableData payloads for the data flow.
//
// Out ports:
//   0 CURSORS  QVariantList  live cursor snapshot  [{id, x, y, vx, vy, m}]
//   1 OBJECTS  QVariantList  live fiducial objects [{id, classId, x, y, angle, ...}]
//   2 EVENTS   QVariantList  frame events: added + updated + removed items
//   3 COUNT    int           live cursor count
//
// Event item shape: {event: add|update|remove, id, profile, x, y, vx, vy, m}.
// Coordinates are raw TUIO (normalized 0..1, origin bottom-left); the FlipY
// property maps y -> 1-y (and mirrors vy/angle) for top-left consumers.

#include "NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include <QtCore/QObject>
#include <QPointer>
#include <QJsonObject>
#include <QVariantMap>
#include <QVariantList>
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include "Common/Devices/TuioReceiver/TuioReceiver.h"
#include "TuioInInterface.hpp"

using QtNodes::ConnectionPolicy;
using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;
using namespace QtNodes;
namespace Nodes
{
    class TuioInDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(int port READ getPort WRITE setPort NOTIFY portChanged)
        Q_PROPERTY(bool flipY READ getFlipY WRITE setFlipY NOTIFY flipYChanged)

    public:
        TuioInDataModel()
        {
            InPortCount = 0;
            OutPortCount = 4;
            CaptionVisible = true;
            Caption = "TUIO Source";
            WidgetEmbeddable = false;
            Resizable = false;
            setup();
        }

        ~TuioInDataModel() override
        {
            if (m_receiver) {
                m_receiver->prepareToQuit();
                delete m_receiver;
                m_receiver = nullptr;
            }
            // 【double-delete 修复 2026-12-28（R6025 崩溃 dmp 实证）】展开节点后
            // setNodeData(WidgetEmbeddable) 会翻转本值，embedQWidget() 经
            // QGraphicsProxyWidget::setWidget 把内嵌控件 reparent 给 proxy——
            // Qt 接管所有权，场景销毁时 proxy 析构已删一次；模型这里再 delete
            // 即 double delete（已释放内存上的虚调用 → 纯虚函数调用 abort）。
            // 守护规则：QPointer 自动感知 proxy 已删（置空跳过）；仍存活但已被
            // reparent（parentWidget 非空）= proxy 拥有，跳过；无 parent 才归模型删。
            // 对齐 Curve1DDataModel 的 m_nodePanel 范式（内嵌面板节点图拥有）。
            if (widget && widget->parentWidget() == nullptr) {
                delete widget;
            }
            widget = nullptr;
            // GlobalEventBus 持原始指针且无 destroyed 自动清理（见
            // GlobalEventBus.hpp subscribe）——不退订则模型死后广播即 UAF。
            GlobalEventBus::instance()->unsubscribe(this);
        }

        void afterModelReady() override
        {
            AbstractDelegateModel::afterModelReady();
            auto bus = GlobalEventBus::instance();
            bus->subscribe(makeFullOscAddress("/port"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/flipY"), this, SLOT(onGlobalEvent(GlobalEvent)));
        }

        void setup()
        {
            widget = new TuioInInterface();
            m_receiver = new TuioReceiver(static_cast<quint16>(m_port));
            connect(m_receiver, &TuioReceiver::frameReceived,
                    this, &TuioInDataModel::onTuioFrame, Qt::QueuedConnection);

            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "port";
                b.control = widget->portSpinBox;
                AbstractDelegateModel::registerExternalBinding("/port", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "flipY";
                b.control = widget->flipYCheck;
                AbstractDelegateModel::registerExternalBinding("/flipY", this, b);
            }

            connect(widget, &TuioInInterface::portChanged,
                    this, &TuioInDataModel::setPort);
            connect(widget, &TuioInInterface::flipYChanged,
                    this, &TuioInDataModel::setFlipY);
        }

        int getPort() const { return m_port; }

        void setPort(int value)
        {
            if (m_port == value) return;
            m_port = value;
            if (m_receiver) {
                m_receiver->setPort(value);
            }
            if (widget && widget->portSpinBox->value() != value) {
                QSignalBlocker blocker(widget->portSpinBox);
                widget->portSpinBox->setValue(value);
            }
            emit portChanged(value);
            AbstractDelegateModel::stateFeedBack("/port", value);
        }

        bool getFlipY() const { return m_flipY; }

        void setFlipY(bool flip)
        {
            if (m_flipY == flip) return;
            m_flipY = flip;
            if (widget && widget->flipYCheck->isChecked() != flip) {
                QSignalBlocker blocker(widget->flipYCheck);
                widget->flipYCheck->setChecked(flip);
            }
            // Re-publish the last frame so downstream sees corrected coordinates.
            if (!m_lastFrame.isEmpty()) {
                publishFrame(m_lastFrame);
            }
            emit flipYChanged(flip);
            AbstractDelegateModel::stateFeedBack("/flipY", flip);
        }

        NodeDataType dataType(PortType portType, PortIndex portIndex) const override
        {
            Q_UNUSED(portIndex)
            switch (portType) {
            case PortType::In:
                return VariableData().type();
            case PortType::Out:
                return VariableData().type();
            case PortType::None:
                break;
            default:
                break;
            }
            return VariableData().type();
        }

        QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
        {
            if (portType != PortType::Out) {
                return "";
            }
            switch (portIndex) {
            case 0: return "CURSORS";
            case 1: return "OBJECTS";
            case 2: return "EVENTS";
            case 3: return "COUNT";
            default: return "";
            }
        }

        std::shared_ptr<NodeData> outData(PortIndex const port) override
        {
            switch (port) {
            case 0:
                return std::make_shared<VariableData>(m_cursorList);
            case 1:
                return std::make_shared<VariableData>(m_objectList);
            case 2:
                return std::make_shared<VariableData>(m_eventList);
            case 3:
                return std::make_shared<VariableData>(m_count);
            default:
                break;
            }
            return std::make_shared<VariableData>();
        }

        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            Q_UNUSED(data);
            Q_UNUSED(portIndex);
        }

        QJsonObject save() const override
        {
            QJsonObject values;
            values["Port"] = m_port;
            values["FlipY"] = m_flipY;
            QJsonObject modelJson = NodeDelegateModel::save();
            modelJson["values"] = values;
            return modelJson;
        }

        void load(const QJsonObject &p) override
        {
            const QJsonValue v = p["values"];
            if (!v.isUndefined() && v.isObject()) {
                setPort(v["Port"].toInt(3333));
                setFlipY(v["FlipY"].toBool(false));
            }
        }

        QWidget *embeddedWidget() override { return widget; }

        ConnectionPolicy portConnectionPolicy(PortType portType, PortIndex index) const override
        {
            Q_UNUSED(index);
            Q_UNUSED(portType);
            return ConnectionPolicy::Many;
        }

    Q_SIGNALS:
        void portChanged(int value);
        void flipYChanged(bool value);

    private Q_SLOTS:
        void onGlobalEvent(const GlobalEvent &ev)
        {
            if (ev.kind != GlobalEventKind::Command) return;
            const QString localPath = ev.address.mid(ev.address.lastIndexOf("/") + 1);
            if (localPath == "port") {
                setPort(ev.payload.toInt());
            } else if (localPath == "flipY") {
                setFlipY(ev.payload.toBool());
            }
        }

        void onTuioFrame(const QVariantMap &frame)
        {
            m_lastFrame = frame;
            publishFrame(frame);
        }

    private:
        void publishFrame(const QVariantMap &frame)
        {
            const bool flip = m_flipY;
            m_cursorList = mapFramePoints(frame.value(QStringLiteral("cursors")).toList(), flip);
            m_objectList = mapFramePoints(frame.value(QStringLiteral("objects")).toList(), flip);
            m_blobList = mapFramePoints(frame.value(QStringLiteral("blobs")).toList(), flip);

            m_eventList.clear();
            appendEvents(m_eventList, frame.value(QStringLiteral("added")).toList(), flip);
            appendEvents(m_eventList, frame.value(QStringLiteral("updated")).toList(), flip);
            appendEvents(m_eventList, frame.value(QStringLiteral("removed")).toList(), flip);

            m_count = frame.value(QStringLiteral("count")).toInt();

            emit dataUpdated(0);
            emit dataUpdated(1);
            emit dataUpdated(2);
            emit dataUpdated(3);

            const int addedN = frame.value(QStringLiteral("added")).toList().size();
            const int updatedN = frame.value(QStringLiteral("updated")).toList().size();
            const int removedN = frame.value(QStringLiteral("removed")).toList().size();
            widget->setStatus(QStringLiteral("%1 cursors, %2 objects | +%3 ~%4 -%5")
                                  .arg(m_count)
                                  .arg(m_objectList.size())
                                  .arg(addedN)
                                  .arg(updatedN)
                                  .arg(removedN));
        }

        static void appendEvents(QVariantList &sink, const QVariantList &events, bool flip)
        {
            sink.reserve(sink.size() + events.size());
            for (const QVariant &v : events) {
                sink.append(applyFlip(v.toMap(), flip));
            }
        }

        static QVariantList mapFramePoints(const QVariantList &points, bool flip)
        {
            if (!flip) return points;
            QVariantList out;
            out.reserve(points.size());
            for (const QVariant &v : points) {
                out.append(applyFlip(v.toMap(), flip));
            }
            return out;
        }

        /** y -> 1-y; mirror vy/angle so velocity and rotation stay consistent. */
        static QVariantMap applyFlip(QVariantMap point, bool flip)
        {
            if (flip) {
                if (point.contains(QStringLiteral("y"))) {
                    point.insert(QStringLiteral("y"),
                                 1.0 - point.value(QStringLiteral("y")).toDouble());
                }
                if (point.contains(QStringLiteral("vy"))) {
                    point.insert(QStringLiteral("vy"), -point.value(QStringLiteral("vy")).toDouble());
                }
                if (point.contains(QStringLiteral("angle"))) {
                    point.insert(QStringLiteral("angle"), -point.value(QStringLiteral("angle")).toDouble());
                }
                if (point.contains(QStringLiteral("va"))) {
                    point.insert(QStringLiteral("va"), -point.value(QStringLiteral("va")).toDouble());
                }
            }
            return point;
        }

    private:
        TuioReceiver *m_receiver = nullptr;
        // QPointer 守护：内嵌控件被展开后所有权移交 QGraphicsProxyWidget，
        // proxy 先删时此处自动置空（见析构注释）。
        QPointer<TuioInInterface> widget;
        int m_port = 3333;
        bool m_flipY = false;

        // Output port caches (refreshed once per TUIO frame).
        QVariantList m_cursorList;
        QVariantList m_objectList;
        QVariantList m_blobList;
        QVariantList m_eventList;
        int m_count = 0;
        QVariantMap m_lastFrame;
    };
}
