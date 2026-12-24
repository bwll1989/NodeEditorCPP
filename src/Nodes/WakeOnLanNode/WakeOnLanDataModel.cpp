#include "WakeOnLanDataModel.hpp"

#include <QSignalBlocker>
#include <QTimer>

namespace Nodes
{
    WakeOnLanDataModel::WakeOnLanDataModel()
    {
        InPortCount = 3;
        OutPortCount = 2;
        Caption = PLUGIN_NAME;
        CaptionVisible = true;
        WidgetEmbeddable = true;
        Resizable = false;
        PortEditable = false;

        widget = new WakeOnLanInterface();
        m_mac = widget->macEdit->text().trimmed();
        m_target = widget->targetEdit->text().trimmed();
        m_port = widget->portSpinBox->value();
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
        connect(widget->targetEdit, &QLineEdit::editingFinished, this, [this]() {
            setTarget(widget->targetEdit->text());
        });
        connect(widget->portSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
                this, &WakeOnLanDataModel::setPort);
        connect(widget->repeatSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
                this, &WakeOnLanDataModel::setRepeat);
        connect(widget->intervalSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
                this, &WakeOnLanDataModel::setIntervalMs);
        connect(widget->sendButton, &QPushButton::clicked, this, &WakeOnLanDataModel::send);

        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("mac");
            b.control = widget->macEdit;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/mac"), this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("target");
            b.control = widget->targetEdit;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/target"), this, b);
        }
        {
            NodeDelegateModel::ExternalBinding b;
            b.member = QStringLiteral("port");
            b.control = widget->portSpinBox;
            AbstractDelegateModel::registerExternalBinding(QStringLiteral("/port"), this, b);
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
            case TargetPort: return QStringLiteral("TARGET");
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
        case TargetPort: {
            auto var = std::dynamic_pointer_cast<VariableData>(data);
            m_targetOverride = var ? dataToString(*var).trimmed() : QString();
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
        values[QStringLiteral("target")] = m_target;
        values[QStringLiteral("port")] = m_port;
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
        if (values.contains(QStringLiteral("target"))) {
            setTarget(values.value(QStringLiteral("target")).toString(m_target));
        }
        if (values.contains(QStringLiteral("port"))) {
            setPort(values.value(QStringLiteral("port")).toInt(m_port));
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
        AbstractDelegateModel::stateFeedBack(QStringLiteral("/mac"), m_mac);
    }

    void WakeOnLanDataModel::setTarget(const QString &target)
    {
        const QString trimmed = target.trimmed();
        if (m_target == trimmed) {
            return;
        }
        m_target = trimmed;
        {
            QSignalBlocker blocker(widget->targetEdit);
            widget->targetEdit->setText(m_target);
        }
        Q_EMIT targetChanged(m_target);
        AbstractDelegateModel::stateFeedBack(QStringLiteral("/target"), m_target);
    }

    void WakeOnLanDataModel::setPort(int port)
    {
        const int clamped = qBound(1, port, 65535);
        if (m_port == clamped) {
            return;
        }
        m_port = clamped;
        {
            QSignalBlocker blocker(widget->portSpinBox);
            widget->portSpinBox->setValue(m_port);
        }
        Q_EMIT portChanged(m_port);
        AbstractDelegateModel::stateFeedBack(QStringLiteral("/port"), m_port);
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
        AbstractDelegateModel::stateFeedBack(QStringLiteral("/repeat"), m_repeat);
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
        AbstractDelegateModel::stateFeedBack(QStringLiteral("/interval"), m_intervalMs);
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

        const QString targetText = m_targetOverride.isEmpty() ? m_target : m_targetOverride;
        QHostAddress address;
        if (!WakeOnLan::parseIpv4Target(targetText, address)) {
            reportFailure(QStringLiteral("Invalid IPv4 target address: %1")
                              .arg(targetText.isEmpty() ? QStringLiteral("<empty>") : targetText));
            return;
        }

        m_packet = WakeOnLan::buildMagicPacket(mac);
        m_targetAddress = address;
        m_targetText = targetText;
        m_macText = WakeOnLan::formatMacAddress(mac);
        m_totalCount = m_repeat;
        sendOnePacket();
    }

    void WakeOnLanDataModel::sendOnePacket()
    {
        const qint64 written = m_socket->writeDatagram(
            m_packet, m_targetAddress, static_cast<quint16>(m_port));
        if (written != m_packet.size()) {
            reportFailure(QStringLiteral("UDP send failed to %1:%2: %3")
                              .arg(m_targetText)
                              .arg(m_port)
                              .arg(m_socket->errorString()));
            return;
        }

        ++m_sentCount;
        const QString message = QStringLiteral("Sent magic packet %1/%2 to %3:%4 for %5")
                                    .arg(m_sentCount)
                                    .arg(m_totalCount)
                                    .arg(m_targetText)
                                    .arg(m_port)
                                    .arg(m_macText);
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
        widget->updateStatus(ok, message);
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
