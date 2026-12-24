/**
 * @file WakeOnLanDataModel.hpp
 * @brief Wake-on-LAN node: sends UDP magic packets to wake computers on the LAN
 */
#pragma once

#include <memory>

#include <QByteArray>
#include <QHostAddress>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUdpSocket>

#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/DataTypes/NodeDataList.hpp"
#include "WakeOnLanInterface.hpp"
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
            MacPort = 1,     ///< optional MAC address override (string)
            TargetPort = 2   ///< optional IPv4 broadcast address override (string)
        };
        enum OutputPort : PortIndex {
            SentPort = 0,   ///< bool: last send attempt succeeded
            StatusPort = 1  ///< string: human-readable result message
        };

        Q_PROPERTY(QString mac READ mac WRITE setMac NOTIFY macChanged)
        Q_PROPERTY(QString target READ target WRITE setTarget NOTIFY targetChanged)
        Q_PROPERTY(int port READ port WRITE setPort NOTIFY portChanged)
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
        QString target() const { return m_target; }
        int port() const { return m_port; }
        int repeat() const { return m_repeat; }
        int intervalMs() const { return m_intervalMs; }
        bool sent() const { return m_sent; }
        QString status() const { return m_status; }

        void setMac(const QString &mac);
        void setTarget(const QString &target);
        void setPort(int port);
        void setRepeat(int repeat);
        void setIntervalMs(int intervalMs);

    public Q_SLOTS:
        void send();

    Q_SIGNALS:
        void macChanged(const QString &mac);
        void targetChanged(const QString &target);
        void portChanged(int port);
        void repeatChanged(int repeat);
        void intervalMsChanged(int intervalMs);
        void sentChanged(bool sent);
        void statusChanged(const QString &status);

    private Q_SLOTS:
        void onRepeatTimeout();

    private:
        void setSent(bool ok, const QString &message);
        void sendOnePacket();
        void reportFailure(const QString &message);
        static bool isBoolFalse(const VariableData &data);
        static QString dataToString(const VariableData &data);

        WakeOnLanInterface *widget = nullptr;
        QUdpSocket *m_socket = nullptr;
        QTimer *m_repeatTimer = nullptr;

        QByteArray m_packet;
        QHostAddress m_targetAddress;
        int m_sentCount = 0;
        int m_totalCount = 0;
        QString m_targetText;
        QString m_macText;

        QString m_macOverride;
        QString m_targetOverride;

        std::shared_ptr<VariableData> m_sentOutput;
        std::shared_ptr<VariableData> m_statusOutput;

        QString m_mac;
        QString m_target = QStringLiteral("255.255.255.255");
        int m_port = WakeOnLan::kDefaultPort;
        int m_repeat = 3;
        int m_intervalMs = 100;
        bool m_sent = false;
        QString m_status = QStringLiteral("Ready");
    };
}
