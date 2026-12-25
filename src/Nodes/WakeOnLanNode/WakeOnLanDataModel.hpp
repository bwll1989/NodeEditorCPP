/**
 * @file WakeOnLanDataModel.hpp
 * @brief Wake-on-LAN node: broadcasts UDP magic packets via a selected NIC to wake LAN computers
 */
#pragma once

#include <memory>

#include <QByteArray>
#include <QHostAddress>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUdpSocket>
#include <QVector>

#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include "Common/DataTypes/NodeDataList.hpp"
#include "WakeOnLanInterface.hpp"
#include "WakeOnLanNet.hpp"
#include "WakeOnLanPacket.hpp"
#include "PluginDefinition.hpp"

using QtNodes::ConnectionPolicy;
using QtNodes::NodeData;
using QtNodes::NodeDataType;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;

namespace Nodes
{
    class WakeOnLanDataModel : public AbstractDelegateModel
    {
        Q_OBJECT

        enum InputPort : PortIndex {
            TriggerPort = 0, ///< any non-false data triggers a magic packet burst
            MacPort = 1      ///< optional MAC address override (string)
        };
        enum OutputPort : PortIndex {
            SentPort = 0,   ///< bool: last send attempt succeeded
            StatusPort = 1  ///< string: human-readable result message
        };

        Q_PROPERTY(QString mac READ mac WRITE setMac NOTIFY macChanged)
        Q_PROPERTY(QString interfaceName READ interfaceName WRITE setInterfaceName NOTIFY interfaceChanged)
        Q_PROPERTY(int repeat READ repeat WRITE setRepeat NOTIFY repeatChanged)
        Q_PROPERTY(int intervalMs READ intervalMs WRITE setIntervalMs NOTIFY intervalMsChanged)
        Q_PROPERTY(bool sent READ sent NOTIFY sentChanged)
        Q_PROPERTY(QString status READ status NOTIFY statusChanged)

    public:
        WakeOnLanDataModel();
        ~WakeOnLanDataModel() override;

        NodeDataType dataType(PortType, PortIndex) const override;
        QString portCaption(PortType portType, PortIndex portIndex) const override;
        std::shared_ptr<NodeData> outData(PortIndex const portIndex) override;
        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override;
        ConnectionPolicy portConnectionPolicy(PortType portType, PortIndex) const override;
        QJsonObject save() const override;
        void load(const QJsonObject &p) override;
        QWidget *embeddedWidget() override;

        QString mac() const { return m_mac; }
        QString interfaceName() const { return m_interfaceName; }
        int repeat() const { return m_repeat; }
        int intervalMs() const { return m_intervalMs; }
        bool sent() const { return m_sent; }
        QString status() const { return m_status; }

        void setMac(const QString &mac);
        void setInterfaceName(const QString &name);
        void setRepeat(int repeat);
        void setIntervalMs(int intervalMs);

    public Q_SLOTS:
        void send();
        void refreshInterfaces();

    Q_SIGNALS:
        void macChanged(const QString &mac);
        void interfaceChanged(const QString &name);
        void repeatChanged(int repeat);
        void intervalMsChanged(int intervalMs);
        void sentChanged(bool sent);
        void statusChanged(const QString &status);

    protected:
        void afterModelReady() override;

    private Q_SLOTS:
        void onRepeatTimeout();
        void onGlobalEvent(const GlobalEvent &ev);

    private:
        void setSent(bool ok, const QString &message);
        void sendOnePacket();
        void reportFailure(const QString &message);
        bool resolveSelectedInterface(QHostAddress &localIp, QHostAddress &broadcast,
                                      QString &label) const;
        static bool isBoolFalse(const VariableData &data);
        static QString dataToString(const VariableData &data);

        WakeOnLanInterface *widget = nullptr;
        QUdpSocket *m_socket = nullptr;
        QTimer *m_repeatTimer = nullptr;

        QVector<WakeOnLan::NetInterface> m_interfaces;
        QByteArray m_packet;
        QHostAddress m_localAddress;
        QHostAddress m_broadcastAddress;
        int m_sentCount = 0;
        int m_totalCount = 0;
        QString m_broadcastText;
        QString m_interfaceText;
        QString m_macText;

        QString m_macOverride;

        std::shared_ptr<VariableData> m_sentOutput;
        std::shared_ptr<VariableData> m_statusOutput;

        QString m_mac;
        QString m_interfaceName;
        int m_repeat = 3;
        int m_intervalMs = 100;
        bool m_sent = false;
        QString m_status = QStringLiteral("Ready");
    };
}
