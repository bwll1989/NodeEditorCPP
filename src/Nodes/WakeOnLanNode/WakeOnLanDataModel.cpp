#include "WakeOnLanDataModel.hpp"

#include <QSignalBlocker>
#include <QTimer>

#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"

namespace Nodes
{
    WakeOnLanDataModel::WakeOnLanDataModel()
    {
        InPortCount = 2;
        OutPortCount = 2;
        Caption = PLUGIN_NAME;
        CaptionVisible = true;
        WidgetEmbeddable = true;
        Resizable = false;
        PortEditable = false;

        widget = new WakeOnLanInterface();
        m_mac = widget->macEdit->text().trimmed();
        m_repeat = widget->repeatSpinBox->value();
        m_intervalMs = widget->intervalSpinBox->value();

        m_sentOutput = std::make_shared<VariableData>(QVariant(false));
        m_statusOutput = std::make_shared<VariableData>(QVariant(m_status));

        m_socket = new QUdpSocket(this);

        m_repeatTimer = new QTimer(this);
        m_repeatTimer->setSingleShot(true);
        connect(m_repeatTimer, &QTimer::timeout, this, &WakeOnLanDataModel::onRepeatTimeout);

        connect(widget->macEdit, &QLineEdit::editingFinished, this, [this]() {
            setMac(widget->macEdit->text());
        });
        connect(widget->interfaceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) {
                    setInterfaceName(widget->interfaceCombo->currentData().toString());
                });
        connect(widget->interfaceRefreshButton, &QPushButton::clicked,
                this, &WakeOnLanDataModel::refreshInterfaces);
        connect(widget->repeatSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
                this, &WakeOnLanDataModel::setRepeat);
        connect(widget->intervalSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
                this, &WakeOnLanDataModel::setIntervalMs);
        connect(widget->sendButton, &QPushButton::clicked, this, &WakeOnLanDataModel::send);

        refreshInterfaces();

        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("mac");
            b.control = widget->macEdit;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/mac"), this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("interfaceName");
            b.control = widget->interfaceCombo;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/interface"), this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("repeat");
            b.control = widget->repeatSpinBox;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/repeat"), this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("intervalMs");
            b.control = widget->intervalSpinBox;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/interval"), this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("send");
            b.control = widget->sendButton;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/send"), this, b);
        }
    }

    WakeOnLanDataModel::~WakeOnLanDataModel()
    {
        m_repeatTimer->stop();
        if (m_socket) {
            m_socket->close();
        }
    }

    void WakeOnLanDataModel::afterModelReady()
    {
        GlobalEventBus *bus = GlobalEventBus::instance();
        bus->subscribe(makeFullOscAddress(QStringLiteral("/mac")), this, SLOT(onGlobalEvent(GlobalEvent)));
        bus->subscribe(makeFullOscAddress(QStringLiteral("/interface")), this, SLOT(onGlobalEvent(GlobalEvent)));
        bus->subscribe(makeFullOscAddress(QStringLiteral("/repeat")), this, SLOT(onGlobalEvent(GlobalEvent)));
        bus->subscribe(makeFullOscAddress(QStringLiteral("/interval")), this, SLOT(onGlobalEvent(GlobalEvent)));
        bus->subscribe(makeFullOscAddress(QStringLiteral("/send")), this, SLOT(onGlobalEvent(GlobalEvent)));
    }

    void WakeOnLanDataModel::onGlobalEvent(const GlobalEvent &ev)
    {
        if (ev.kind != GlobalEventKind::Command) {
            return;
        }
        const QString addr = ev.address;
        if (addr == makeFullOscAddress(QStringLiteral("/mac"))) {
            setMac(ev.payload.toString());
        } else if (addr == makeFullOscAddress(QStringLiteral("/interface"))) {
            setInterfaceName(ev.payload.toString());
        } else if (addr == makeFullOscAddress(QStringLiteral("/repeat"))) {
            setRepeat(ev.payload.toInt());
        } else if (addr == makeFullOscAddress(QStringLiteral("/interval"))) {
            setIntervalMs(ev.payload.toInt());
        } else if (addr == makeFullOscAddress(QStringLiteral("/send"))) {
            if (ev.payload.toBool()) {
                send();
            }
        }
    }

    NodeDataType WakeOnLanDataModel::dataType(PortType, PortIndex) const
    {
        return VariableData().type();
    }

    QString WakeOnLanDataModel::portCaption(PortType portType, PortIndex portIndex) const
    {
        if (portType == PortType::In) {
            switch (portIndex) {
            case TriggerPort: return QStringLiteral("TRIGGER");
            case MacPort: return QStringLiteral("MAC");
            default: return {};
            }
        }
        if (portType == PortType::Out) {
            switch (portIndex) {
            case SentPort: return QStringLiteral("SENT");
            case StatusPort: return QStringLiteral("STATUS");
            default: return {};
            }
        }
        return {};
    }

    std::shared_ptr<NodeData> WakeOnLanDataModel::outData(PortIndex const portIndex)
    {
        switch (portIndex) {
        case SentPort: return m_sentOutput;
        case StatusPort: return m_statusOutput;
        default: return nullptr;
        }
    }

    void WakeOnLanDataModel::setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex)
    {
        switch (portIndex) {
        case TriggerPort: {
            if (!data) {
                return;
            }
            auto var = std::dynamic_pointer_cast<VariableData>(data);
            if (var && isBoolFalse(*var)) {
                return;
            }
            send();
            break;
        }
        case MacPort: {
            auto var = std::dynamic_pointer_cast<VariableData>(data);
            m_macOverride = var ? dataToString(*var).trimmed() : QString();
            break;
        }
        default:
            break;
        }
    }

    ConnectionPolicy WakeOnLanDataModel::portConnectionPolicy(PortType portType, PortIndex) const
    {
        return (portType == PortType::In || portType == PortType::Out) ? ConnectionPolicy::Many
                                                                       : ConnectionPolicy::One;
    }

    QJsonObject WakeOnLanDataModel::save() const
    {
        QJsonObject values;
        values[QStringLiteral("mac")] = m_mac;
        values[QStringLiteral("interface")] = m_interfaceName;
        values[QStringLiteral("repeat")] = m_repeat;
        values[QStringLiteral("intervalMs")] = m_intervalMs;
        QJsonObject modelJson = NodeDelegateModel::save();
        modelJson[QStringLiteral("values")] = values;
        return modelJson;
    }

    void WakeOnLanDataModel::load(const QJsonObject &p)
    {
        const QJsonValue v = p.value(QStringLiteral("values"));
        if (!v.isObject()) {
            return;
        }
        const QJsonObject values = v.toObject();
        if (values.contains(QStringLiteral("mac"))) {
            setMac(values.value(QStringLiteral("mac")).toString(m_mac));
        }
        if (values.contains(QStringLiteral("interface"))) {
            setInterfaceName(values.value(QStringLiteral("interface")).toString(m_interfaceName));
        }
        if (values.contains(QStringLiteral("repeat"))) {
            setRepeat(values.value(QStringLiteral("repeat")).toInt(m_repeat));
        }
        if (values.contains(QStringLiteral("intervalMs"))) {
            setIntervalMs(values.value(QStringLiteral("intervalMs")).toInt(m_intervalMs));
        }
    }

    QWidget *WakeOnLanDataModel::embeddedWidget()
    {
        return widget;
    }

    void WakeOnLanDataModel::refreshInterfaces()
    {
        const QString desired = m_interfaceName;
        m_interfaces = WakeOnLan::listActiveIpv4Interfaces();

        {
            QSignalBlocker blocker(widget->interfaceCombo);
            widget->interfaceCombo->clear();
            for (const WakeOnLan::NetInterface &iface : m_interfaces) {
                widget->interfaceCombo->addItem(iface.label, iface.name);
            }
            int idx = widget->interfaceCombo->findData(desired);
            if (idx < 0 && widget->interfaceCombo->count() > 0) {
                idx = 0;
            }
            widget->interfaceCombo->setCurrentIndex(idx);
        }

        const QString actual = widget->interfaceCombo->currentData().toString();
        widget->interfaceCombo->setToolTip(widget->interfaceCombo->currentText());
        if (m_interfaceName != actual) {
            m_interfaceName = actual;
            Q_EMIT interfaceChanged(m_interfaceName);
        }
    }

    bool WakeOnLanDataModel::resolveSelectedInterface(QHostAddress &localIp, QHostAddress &broadcast,
                                                      QString &label) const
    {
        for (const WakeOnLan::NetInterface &iface : m_interfaces) {
            if (iface.name == m_interfaceName) {
                localIp = iface.ip;
                broadcast = iface.broadcast;
                label = iface.label;
                return true;
            }
        }
        return false;
    }

    void WakeOnLanDataModel::setMac(const QString &mac)
    {
        const QString trimmed = mac.trimmed();
        if (m_mac == trimmed) {
            return;
        }
        m_mac = trimmed;
        {
            QSignalBlocker blocker(widget->macEdit);
            widget->macEdit->setText(m_mac);
        }
        Q_EMIT macChanged(m_mac);
    }

    void WakeOnLanDataModel::setInterfaceName(const QString &name)
    {
        if (name.isEmpty() || m_interfaceName == name) {
            return;
        }
        const int idx = widget->interfaceCombo->findData(name);
        if (idx < 0) {
            return; // unknown interface: keep the current valid selection
        }
        m_interfaceName = name;
        {
            QSignalBlocker blocker(widget->interfaceCombo);
            widget->interfaceCombo->setCurrentIndex(idx);
        }
        widget->interfaceCombo->setToolTip(widget->interfaceCombo->currentText());
        Q_EMIT interfaceChanged(m_interfaceName);
    }

    void WakeOnLanDataModel::setRepeat(int repeat)
    {
        const int clamped = qBound(1, repeat, 10);
        if (m_repeat == clamped) {
            return;
        }
        m_repeat = clamped;
        {
            QSignalBlocker blocker(widget->repeatSpinBox);
            widget->repeatSpinBox->setValue(m_repeat);
        }
        Q_EMIT repeatChanged(m_repeat);

    }

    void WakeOnLanDataModel::setIntervalMs(int intervalMs)
    {
        const int clamped = qBound(10, intervalMs, 5000);
        if (m_intervalMs == clamped) {
            return;
        }
        m_intervalMs = clamped;
        {
            QSignalBlocker blocker(widget->intervalSpinBox);
            widget->intervalSpinBox->setValue(m_intervalMs);
        }
        Q_EMIT intervalMsChanged(m_intervalMs);

    }

    void WakeOnLanDataModel::send()
    {
        m_repeatTimer->stop();
        m_sentCount = 0;
        AbstractDelegateModel::stateFeedBack(QStringLiteral("/send"), true);

        const QString macText = m_macOverride.isEmpty() ? m_mac : m_macOverride;
        WakeOnLan::MacAddress mac{};
        if (!WakeOnLan::parseMacAddress(macText, mac)) {
            reportFailure(QStringLiteral("Invalid MAC address: %1")
                              .arg(macText.isEmpty() ? QStringLiteral("<empty>") : macText));
            return;
        }

        QHostAddress localIp;
        QHostAddress broadcast;
        QString label;
        if (!resolveSelectedInterface(localIp, broadcast, label)) {
            reportFailure(QStringLiteral("No network interface selected (press refresh to rescan)"));
            return;
        }

        // Bind the UDP socket to the selected NIC's IPv4 address so the kernel routes
        // the subnet broadcast out of that specific interface.
        m_socket->close();
        if (!m_socket->bind(localIp, 0)) {
            reportFailure(QStringLiteral("Failed to bind UDP socket to %1: %2")
                              .arg(localIp.toString(), m_socket->errorString()));
            return;
        }

        m_packet = WakeOnLan::buildMagicPacket(mac);
        m_localAddress = localIp;
        m_broadcastAddress = broadcast;
        m_broadcastText = broadcast.toString();
        m_interfaceText = label;
        m_macText = WakeOnLan::formatMacAddress(mac);
        m_totalCount = m_repeat;
        sendOnePacket();
    }

    void WakeOnLanDataModel::sendOnePacket()
    {
        const qint64 written = m_socket->writeDatagram(
            m_packet, m_broadcastAddress, WakeOnLan::kUdpPort);
        if (written != m_packet.size()) {
            reportFailure(QStringLiteral("UDP broadcast failed to %1:%2 via %3: %4")
                              .arg(m_broadcastText)
                              .arg(WakeOnLan::kUdpPort)
                              .arg(m_interfaceText, m_socket->errorString()));
            return;
        }

        ++m_sentCount;
        const QString message = QStringLiteral("Sent magic packet %1/%2 to %3:%4 via %5 for %6")
                                    .arg(m_sentCount)
                                    .arg(m_totalCount)
                                    .arg(m_broadcastText)
                                    .arg(WakeOnLan::kUdpPort)
                                    .arg(m_interfaceText, m_macText);
        setSent(true, message);
        qInfo() << "WakeOnLanNode:" << message;

        if (m_sentCount < m_totalCount) {
            m_repeatTimer->start(m_intervalMs);
        } else {
            AbstractDelegateModel::stateFeedBack(QStringLiteral("/send"), false);
        }
    }

    void WakeOnLanDataModel::onRepeatTimeout()
    {
        if (m_sentCount < m_totalCount) {
            sendOnePacket();
        }
    }

    void WakeOnLanDataModel::setSent(bool ok, const QString &message)
    {
        if (m_sent != ok) {
            m_sent = ok;
            m_sentOutput = std::make_shared<VariableData>(QVariant(ok));
            Q_EMIT sentChanged(m_sent);
            Q_EMIT dataUpdated(SentPort);
        }
        m_status = message;
        m_statusOutput = std::make_shared<VariableData>(QVariant(message));
        Q_EMIT statusChanged(m_status);
        Q_EMIT dataUpdated(StatusPort);
    }

    void WakeOnLanDataModel::reportFailure(const QString &message)
    {
        m_repeatTimer->stop();
        qWarning() << "WakeOnLanNode:" << message;
        setSent(false, message);
        AbstractDelegateModel::stateFeedBack(QStringLiteral("/send"), false);
    }

    bool WakeOnLanDataModel::isBoolFalse(const VariableData &data)
    {
        const QVariant value = data.value();
        if (value.typeId() == QMetaType::Bool) {
            return !value.toBool();
        }
        if (value.typeId() == QMetaType::Int || value.typeId() == QMetaType::Double) {
            return value.toDouble() == 0.0;
        }
        const QString text = value.toString().trimmed().toLower();
        return text.isEmpty() || text == QLatin1String("false") || text == QLatin1String("0");
    }

    QString WakeOnLanDataModel::dataToString(const VariableData &data)
    {
        const QVariant value = data.value();
        return value.typeId() == QMetaType::QString ? value.toString() : data.asString();
    }
} // namespace Nodes
