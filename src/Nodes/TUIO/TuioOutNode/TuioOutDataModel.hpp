#pragma once

// Created by WuBin on 2026/12/28.
//
// TUIO Out node — publishes an incoming cursor list as a TUIO 1.1 /tuio/2Dcur
// stream over UDP via the official TUIO11_CPP TuioServer (LGPL-3.0,
// dynamically linked Tuio11.dll).
//
// Input port:
//   0 CURSORS  VariableData whose payload is either
//              - a QVariantList of maps: [{id?, x, y}, ...] (x/y normalized
//                0..1), or
//              - a single QVariantMap {id?, x, y}.
//              Items missing "id" are keyed by their list index. An empty
//              list lifts (removes) every cursor.
//
// One received input == one TUIO frame: the node diffs the desired session
// set against the previous frame and emits add/update/remove accordingly
// through TuioManager (initFrame -> add/update/remove -> commitFrame), which
// emits the canonical alive/set/fseq bundle order on the wire.
//
// Coordinates: TUIO is normalized 0..1 with origin bottom-left; FlipY maps a
// top-left-origin input with y -> 1-y before sending.

#include "NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include <QtCore/QObject>
#include <QPointer>
#include <QJsonObject>
#include <QVariantMap>
#include <QVariantList>
#include <QMap>
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include "TUIO/TuioServer.h"
#include "TUIO/TuioCursor.h"
#include "TuioOutInterface.hpp"

using QtNodes::ConnectionPolicy;
using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;
using namespace QtNodes;
namespace Nodes
{
    class TuioOutDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(QString host READ getHost WRITE setHost NOTIFY hostChanged)
        Q_PROPERTY(int port READ getPort WRITE setPort NOTIFY portChanged)
        Q_PROPERTY(bool flipY READ getFlipY WRITE setFlipY NOTIFY flipYChanged)

    public:
        TuioOutDataModel()
        {
            InPortCount = 1;
            OutPortCount = 0;
            CaptionVisible = true;
            Caption = "TUIO Output";
            WidgetEmbeddable = false;
            Resizable = false;
            setup();
        }

        ~TuioOutDataModel() override
        {
            delete m_server;
            m_server = nullptr;
            // 【double-delete 修复 2026-12-28（R6025 崩溃 dmp 实证）】展开节点后
            // 内嵌控件所有权移交 QGraphicsProxyWidget（场景销毁时 proxy 已删），
            // 模型这里再 delete 即 double delete。守护规则同 TuioInDataModel：
            // QPointer 感知 proxy 已删（置空跳过）；parentWidget 非空 = proxy
            // 拥有，跳过；无 parent 才归模型删。对齐 Curve1DDataModel 范式。
            if (widget && widget->parentWidget() == nullptr) {
                delete widget;
            }
            widget = nullptr;
            // GlobalEventBus 持原始指针且无 destroyed 自动清理——不退订则
            // 模型死后广播即 UAF。
            GlobalEventBus::instance()->unsubscribe(this);
        }

        void afterModelReady() override
        {
            AbstractDelegateModel::afterModelReady();
            auto bus = GlobalEventBus::instance();
            bus->subscribe(makeFullOscAddress("/host"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/port"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/flipY"), this, SLOT(onGlobalEvent(GlobalEvent)));
        }

        void setup()
        {
            widget = new TuioOutInterface();
            rebuildServer();

            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "host";
                b.control = widget->hostEdit;
                AbstractDelegateModel::registerExternalBinding("/host", this, b);
            }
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

            connect(widget, &TuioOutInterface::hostChanged,
                    this, &TuioOutDataModel::setHost);
            connect(widget, &TuioOutInterface::portChanged,
                    this, &TuioOutDataModel::setPort);
            connect(widget, &TuioOutInterface::flipYChanged,
                    this, &TuioOutDataModel::setFlipY);
        }

        QString getHost() const { return m_host; }

        void setHost(const QString &host)
        {
            const QString trimmed = host.trimmed();
            if (trimmed.isEmpty() || trimmed == m_host) return;
            m_host = trimmed;
            if (widget && widget->hostEdit->text() != m_host) {
                QSignalBlocker blocker(widget->hostEdit);
                widget->hostEdit->setText(m_host);
            }
            rebuildServer();
            emit hostChanged(m_host);
            AbstractDelegateModel::stateFeedBack("/host", m_host);
        }

        int getPort() const { return m_port; }

        void setPort(int value)
        {
            if (value < 0 || value > 65535 || m_port == value) return;
            m_port = value;
            if (widget && widget->portSpinBox->value() != value) {
                QSignalBlocker blocker(widget->portSpinBox);
                widget->portSpinBox->setValue(value);
            }
            rebuildServer();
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
            if (portType != PortType::In) {
                return "";
            }
            switch (portIndex) {
            case 0: return "CURSORS";
            default: return "";
            }
        }

        std::shared_ptr<NodeData> outData(PortIndex const port) override
        {
            Q_UNUSED(port);
            return nullptr;
        }

        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            Q_UNUSED(portIndex);
            if (data == nullptr) {
                // Upstream disconnected: lift every cursor so receivers
                // don't keep ghost points forever.
                emitFrame(QVariantList());
                return;
            }
            auto payload = std::dynamic_pointer_cast<VariableData>(data);
            if (!payload) {
                return;
            }
            emitFrame(payload->asList());
        }

        QJsonObject save() const override
        {
            QJsonObject values;
            values["Host"] = m_host;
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
                setHost(v["Host"].toString(QStringLiteral("127.0.0.1")));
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
        void hostChanged(const QString &host);
        void portChanged(int value);
        void flipYChanged(bool value);

    private Q_SLOTS:
        void onGlobalEvent(const GlobalEvent &ev)
        {
            if (ev.kind != GlobalEventKind::Command) return;
            const QString localPath = ev.address.mid(ev.address.lastIndexOf("/") + 1);
            if (localPath == "host") {
                setHost(ev.payload.toString());
            } else if (localPath == "port") {
                setPort(ev.payload.toInt());
            } else if (localPath == "flipY") {
                setFlipY(ev.payload.toBool());
            }
        }

    private:
        void rebuildServer()
        {
            delete m_server;
            m_server = nullptr;
            m_sessions.clear();
            m_server = new TUIO::TuioServer(m_host.toUtf8().constData(), m_port);
            // Only the cursor profile for now: the node's contract is cursors.
            m_server->enableObjectProfile(false);
            m_server->enableBlobProfile(false);
            qDebug() << "[TuioOutNode] sending TUIO/UDP to" << m_host << ":" << m_port;
        }

        /** Apply y-flip and clamp to the normalized TUIO range. */
        QPair<double, double> resolvePoint(const QVariantMap &item, int fallbackIndex) const
        {
            double x = item.value(QStringLiteral("x")).toDouble();
            double y = item.value(QStringLiteral("y")).toDouble();
            if (m_flipY) {
                y = 1.0 - y;
            }
            x = qBound(0.0, x, 1.0);
            y = qBound(0.0, y, 1.0);
            Q_UNUSED(fallbackIndex);
            return qMakePair(x, y);
        }

        QString sessionKey(const QVariantMap &item, int index) const
        {
            if (item.contains(QStringLiteral("id"))) {
                return item.value(QStringLiteral("id")).toString();
            }
            return QString::number(index);
        }

        void emitFrame(const QVariantList &points)
        {
            if (!m_server) {
                return;
            }

            // TuioManager contract: mark the frame start so session points
            // get the current frame time and fseq advances on commitFrame.
            m_server->initFrame(TUIO::TuioTime::getSessionTime());

            // Desired session set for this frame.
            QHash<QString, QPair<double, double>> desired;
            desired.reserve(points.size());
            for (int i = 0; i < points.size(); ++i) {
                const QVariantMap item = points.at(i).toMap();
                // TuioIn snapshot items removed this frame ride along with
                // event="remove" for exactly one frame — they are NOT live
                // cursors; treating them as desired would resurrect a ghost
                // point for one frame and then remove it again.
                if (item.value(QStringLiteral("event")).toString() == QLatin1String("remove")) {
                    continue;
                }
                if (!item.contains(QStringLiteral("x")) || !item.contains(QStringLiteral("y"))) {
                    continue;
                }
                const QPair<double, double> xy = resolvePoint(item, i);
                desired.insert(sessionKey(item, i), xy);
            }

            // Remove sessions that vanished since the previous frame.
            for (auto it = m_sessions.begin(); it != m_sessions.end();) {
                if (!desired.contains(it.key())) {
                    m_server->removeTuioCursor(it.value());
                    it = m_sessions.erase(it);
                } else {
                    ++it;
                }
            }

            // Add new / move existing sessions.
            int moved = 0;
            for (auto it = desired.constBegin(); it != desired.constEnd(); ++it) {
                const auto sit = m_sessions.constFind(it.key());
                if (sit != m_sessions.constEnd()) {
                    TUIO::TuioCursor *tcur = sit.value();
                    if (tcur->getX() != it.value().first || tcur->getY() != it.value().second) {
                        m_server->updateTuioCursor(tcur, static_cast<float>(it.value().first),
                                                   static_cast<float>(it.value().second));
                        ++moved;
                    }
                } else {
                    TUIO::TuioCursor *tcur =
                        m_server->addTuioCursor(static_cast<float>(it.value().first),
                                                static_cast<float>(it.value().second));
                    m_sessions.insert(it.key(), tcur);
                    ++moved;
                }
            }

            m_server->commitFrame();

            widget->setStatus(QStringLiteral("%1 cursors | %2 touched")
                                  .arg(m_sessions.size())
                                  .arg(moved));
        }

    private:
        // QPointer 守护：内嵌控件被展开后所有权移交 QGraphicsProxyWidget，
        // proxy 先删时此处自动置空（见析构注释）。
        QPointer<TuioOutInterface> widget;
        TUIO::TuioServer *m_server = nullptr;
        QMap<QString, TUIO::TuioCursor *> m_sessions;
        QString m_host = QStringLiteral("127.0.0.1");
        int m_port = 3333;
        bool m_flipY = false;
    };
}
