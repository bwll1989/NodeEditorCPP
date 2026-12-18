#pragma once

#include <QtCore/QObject>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonArray>
#include <QtCore/QByteArray>
#include <QtCore/QDataStream>
#include <QtCore/QDateTime>
#include <QtCore/QTimer>

#include "NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include "PJLinkInterface.hpp"
#include <iostream>
#include <qcryptographichash.h>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QSlider>
#include <QtWidgets/QSpinBox>
#include "QGridLayout"
#include <QtCore/qglobal.h>
#include <QThread>
#include "Common/Devices/TcpClient/TcpClient.h"
#include "QMutex"
#include "PluginDefinition.hpp"
#include  "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include <QCoreApplication>

using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
class QLineEdit;

using namespace NodeDataTypes;
using namespace QtNodes;
namespace Nodes
{
    /**
     * @brief PJLink触发事件收集系统节点数据模型
     * 
     * 实现PJLink协议解析，支持：
     * - 接收PJLink消息帧
     * - 解析消息头和JSON数据
     * - 提取SignalID和相关数据
     * - 以VariableData形式输出解析结果
     * - 每5秒发送心跳包维持连接
     */
    class PJLinkDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(QString host READ getHost WRITE setHost NOTIFY hostChanged)
        Q_PROPERTY(int port READ getPort WRITE setPort NOTIFY portChanged)
        Q_PROPERTY(QString password READ getPassword WRITE setPassword NOTIFY passwordChanged)
        Q_PROPERTY(QString customCommand READ getCustomCommand WRITE setCustomCommand NOTIFY customCommandChanged)
        Q_PROPERTY(bool connected READ connected WRITE setConnected NOTIFY connectedChanged)
        Q_PROPERTY(bool powerOn READ powerOn WRITE setPowerOn NOTIFY powerOnChanged)
        Q_PROPERTY(bool powerOff READ powerOff WRITE setPowerOff NOTIFY powerOffChanged)
        Q_PROPERTY(bool muteOn READ muteOn WRITE setMuteOn NOTIFY muteOnChanged)
        Q_PROPERTY(bool muteOff READ muteOff WRITE setMuteOff NOTIFY muteOffChanged)
        Q_PROPERTY(bool sendCustom READ sendCustom WRITE setSendCustom NOTIFY sendCustomChanged)

    public:
        /**
         * @brief 构造函数，初始化PJLink节点
         */
        PJLinkDataModel(){
            // 设置端口数量和基本属性
            InPortCount = 3;  //
            OutPortCount = 1; // 输出端口：SIGNAL_ID
            CaptionVisible = true;
            PortEditable = false;
            Caption = PLUGIN_NAME;
            WidgetEmbeddable = false;
            Resizable = false;
            
            // 初始化数据
            m_inData = std::make_shared<VariableData>();
            m_connectionStatus = std::make_shared<VariableData>();
            
            // 初始化心跳定时器
            m_heartbeatTimer = new QTimer(this);
            m_heartbeatTimer->setInterval(5000); // 5秒间隔
            connect(m_heartbeatTimer, &QTimer::timeout, this, &PJLinkDataModel::sendHeartbeat);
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
                b.member = "password";
                b.control = widget->passwordLineEdit;
                AbstractDelegateModel::registerExternalBinding("/password", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "customCommand";
                b.control = widget->customCommandLineEdit;
                AbstractDelegateModel::registerExternalBinding("/customCommand", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "powerOn";
                b.control = widget->powerOnButton;
                AbstractDelegateModel::registerExternalBinding("/powerOn", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "powerOff";
                b.control = widget->powerOffButton;
                AbstractDelegateModel::registerExternalBinding("/powerOff", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "muteOn";
                b.control = widget->muteOnButton;
                AbstractDelegateModel::registerExternalBinding("/muteOn", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "muteOff";
                b.control = widget->muteOffButton;
                AbstractDelegateModel::registerExternalBinding("/muteOff", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "sendCustom";
                b.control = widget->customCommandButton;
                AbstractDelegateModel::registerExternalBinding("/custom", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "connected";
                b.control = widget->connectionStatusLabel;
                AbstractDelegateModel::registerExternalBinding("/connect", this, b);
            }
            // 同步UI初始值
            m_host = widget->hostEdit->text();
            m_port = widget->portSpinBox->value();
            m_password = widget->passwordLineEdit->text();
            m_customPJLinkCommand = widget->customCommandLineEdit->text();
            if (m_host.isEmpty()) {
                m_host = "192.168.0.10";
                widget->hostEdit->setText(m_host);
            }

            // 连接信号和槽
            connect(this, &PJLinkDataModel::connectTCPServer, client, &TcpClient::connectToServer, Qt::QueuedConnection);
            connect(client, &TcpClient::isReady, this, &PJLinkDataModel::onConnectionStatusChanged, Qt::QueuedConnection);
            connect(client, &TcpClient::recMsg, this, &PJLinkDataModel::recMsg, Qt::QueuedConnection);
            
            // UI -> Property connections
            connect(widget->hostEdit, &QLineEdit::editingFinished, this, [this](){
                setHost(widget->hostEdit->text());
            });
            connect(widget->portSpinBox, &IntDragValueWidget::valueChanged, this, &PJLinkDataModel::setPort);
            connect(widget->passwordLineEdit, &QLineEdit::editingFinished, this, [this](){
                setPassword(widget->passwordLineEdit->text());
            });
            connect(widget->customCommandLineEdit, &QLineEdit::editingFinished, this, [this](){
                setCustomCommand(widget->customCommandLineEdit->text());
            });

            connect(this, &PJLinkDataModel::stopTCPClient, client, &TcpClient::stopTimer, Qt::QueuedConnection);
            
            connect(widget->powerOnButton, &QPushButton::clicked, this, [this]() {
                setPowerOn(true);
            });
            connect(widget->powerOffButton, &QPushButton::clicked, this, [this]() {
                setPowerOff(true);
            });
            connect(widget->muteOnButton, &QPushButton::clicked, this, [this]() {
                setMuteOn(true);
            });
            connect(widget->muteOffButton, &QPushButton::clicked, this, [this]() {
                setMuteOff(true);
            });
            connect(widget->customCommandButton, &QPushButton::clicked, this, [this]() {
                setSendCustom(true);
            });
            connect(widget->customCommandLineEdit, &QLineEdit::editingFinished, this, [this]() {
                setCustomCommand(widget->customCommandLineEdit->text());
                setSendCustom(true);
            });
            // 自动连接
            hostChange();
            // 初始化认证状态
            m_isAuthenticated = false;
            m_randomKey = "";
        }
        
        /**
         * @brief 析构函数，清理资源
         */
        ~PJLinkDataModel(){
            // 停止心跳定时器
            if (m_heartbeatTimer) {
                m_heartbeatTimer->stop();
            }
            
            client->disconnectFromServer();
            delete client;
            client=nullptr;
        }

        void afterModelReady() override
        {
            AbstractDelegateModel::afterModelReady();
            auto bus = GlobalEventBus::instance();
            
            // Properties
            bus->subscribe(makeFullOscAddress("/host"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/port"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/password"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/customCommand"), this, SLOT(onGlobalEvent(GlobalEvent)));
            
            // Commands
            bus->subscribe(makeFullOscAddress("/powerOn"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/powerOff"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/muteOn"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/muteOff"), this, SLOT(onGlobalEvent(GlobalEvent)));
            bus->subscribe(makeFullOscAddress("/custom"), this, SLOT(onGlobalEvent(GlobalEvent)));
        }

    public:
        /**
         * @brief 获取端口标题
         * @param portType 端口类型
         * @param portIndex 端口索引
         * @return 端口标题
         */
        QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
        {
            switch (portType) {
            case PortType::In:
                switch (portIndex) {
                case 0:
                    return "POWER";
                case 1:
                    return "MUTE";
                case 2:
                        return "CUSTOM";
                default:
                    break;
                }
            case PortType::Out:
                switch (portIndex)
                {
                case 0:
                    return "STATUS";
                default:
                    break;
                }
            default:
                break;
            }
            return "";
        }

        /**
         * @brief 获取端口数据类型
         * @param portType 端口类型
         * @param portIndex 端口索引
         * @return 数据类型
         */
        NodeDataType dataType(PortType portType, PortIndex portIndex) const override
        {
            Q_UNUSED(portIndex)
            Q_UNUSED(portType)
            return VariableData().type();
        }

       /**
         * @brief 获取输出数据
         * @param portIndex 端口索引
         * @return 输出数据
         */
        std::shared_ptr<NodeData> outData(PortIndex const portIndex) override
        {
            switch (portIndex)
            {
            case 0:
                return m_connectionStatus;  // 连接状态
            default:
                return nullptr;
            }
        }

        /**
         * @brief 设置输入数据
         * @param data 输入数据
         * @param portIndex 端口索引
         */
        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            if (data == nullptr) {
                return;
            }
            auto inData = std::dynamic_pointer_cast<VariableData>(data);
            if (!inData) {
                // qWarning() << "PJLink: setInData cast to VariableData failed on port" << portIndex;
                return;
            }
            m_inData = inData;
            const bool on = m_inData->asBool();
            // qDebug() << "PJLink: setInData port" << portIndex << "on=" << on
            //          << "default=" << m_inData->value().toString();
            switch (portIndex) {
            case 0:
                if (on) {
                    setPowerOn(true);
                } else {
                    setPowerOff(true);
                }
                break;
            case 1:
                if (on) {
                    setMuteOn(true);
                } else {
                    setMuteOff(true);
                }
                break;
            case 2:
                if (on) {
                    setSendCustom(true);
                }
                break;
            default:
                break;
            }
        }

        /**
         * @brief 获取嵌入式控件
         * @return 控件指针
         */
        QWidget *embeddedWidget() override
        {
            return widget;
        }

        /**
     * @brief 保存节点配置
     * @return JSON对象
     */
    QJsonObject save() const override
    {
        QJsonObject modelJson1;
        modelJson1["IP"] = m_host;
        modelJson1["Port"] = m_port;
        modelJson1["Password"] = m_password;
        modelJson1["CustomCommand"] = m_customPJLinkCommand;
        QJsonObject modelJson = NodeDelegateModel::save();
        modelJson["values"] = modelJson1;
        return modelJson;
    }
    
    /**
     * @brief 加载节点配置
     * @param p JSON对象
     */
    void load(const QJsonObject &p) override
    {
        QJsonValue v = p["values"];
        if (!v.isUndefined() && v.isObject()) {
            if (v["IP"].isString()) setHost(v["IP"].toString());
            if (v["Port"].isDouble()) setPort(v["Port"].toInt());
            if (v["Password"].isString()) setPassword(v["Password"].toString());
            if (v["CustomCommand"].isString()) setCustomCommand(v["CustomCommand"].toString());
        }
    }

    ConnectionPolicy portConnectionPolicy(PortType portType, PortIndex index) const override {
        auto result = ConnectionPolicy::One;
        switch (portType) {
            case PortType::In:
                result = ConnectionPolicy::Many;
                break;
            case PortType::Out:
                result = ConnectionPolicy::Many;
                break;
            case PortType::None:
                break;
        }

        return result;
    }
    
    public: // Getters and Setters
        bool connected() const { return m_connected; }
        void setConnected(bool value)
        {
            if (m_connected == value) return;
            m_connected = value;
            if (widget) {
                widget->updateConnectionStatus(value);
            }
            emit connectedChanged(value);
            // AbstractDelegateModel::stateFeedBack("/connect", value);
            // AbstractDelegateModel::stateFeedBack("/status", value);
        }

        bool powerOn() const { return m_powerOn; }
        void setPowerOn(bool value)
        {
            if (!value) return;
            if (!m_powerOn) {
                m_powerOn = true;
                emit powerOnChanged(m_powerOn);
                sendPJLinkCommand("POWR", "1");
                m_powerOn = false;
                emit powerOnChanged(m_powerOn);
            } else {
                sendPJLinkCommand("POWR", "1");
            }
        }

        bool powerOff() const { return m_powerOff; }
        void setPowerOff(bool value)
        {
            if (!value) return;
            if (!m_powerOff) {
                m_powerOff = true;
                emit powerOffChanged(m_powerOff);
                sendPJLinkCommand("POWR", "0");
                m_powerOff = false;
                emit powerOffChanged(m_powerOff);
            } else {
                sendPJLinkCommand("POWR", "0");
            }
        }

        bool muteOn() const { return m_muteOn; }
        void setMuteOn(bool value)
        {
            if (!value) return;
            if (!m_muteOn) {
                m_muteOn = true;
                emit muteOnChanged(m_muteOn);
                sendPJLinkCommand("AVMT", "31");
                m_muteOn = false;
                emit muteOnChanged(m_muteOn);
            } else {
                sendPJLinkCommand("AVMT", "31");
            }
        }

        bool muteOff() const { return m_muteOff; }
        void setMuteOff(bool value)
        {
            if (!value) return;
            if (!m_muteOff) {
                m_muteOff = true;
                emit muteOffChanged(m_muteOff);
                sendPJLinkCommand("AVMT", "30");
                m_muteOff = false;
                emit muteOffChanged(m_muteOff);
            } else {
                sendPJLinkCommand("AVMT", "30");
            }
        }

        bool sendCustom() const { return m_sendCustom; }
        void setSendCustom(bool value)
        {
            if (!value) return;

            if (!m_sendCustom) {
                m_sendCustom = true;
                emit sendCustomChanged(m_sendCustom);
                sendCustomPJLinkCommand(m_customPJLinkCommand);
                m_sendCustom = false;
                emit sendCustomChanged(m_sendCustom);
            } else {
                sendCustomPJLinkCommand(m_customPJLinkCommand);
            }
        }

        QString getHost() const { return m_host; }
        void setHost(const QString &value) {
            if (m_host == value) return;
            m_host = value;
            if (widget && widget->hostEdit->text() != value) {
                QSignalBlocker blocker(widget->hostEdit);
                widget->hostEdit->setText(value);
            }
            emit hostChanged(value);

            hostChange();
        }

        int getPort() const { return m_port; }
        void setPort(int value) {
            if (m_port == value) return;
            m_port = value;
            if (widget && widget->portSpinBox->value() != value) {
                QSignalBlocker blocker(widget->portSpinBox);
                widget->portSpinBox->setValue(value);
            }
            emit portChanged(value);

            hostChange();
        }

        QString getPassword() const { return m_password; }
        void setPassword(const QString &value) {
            if (m_password == value) return;
            m_password = value;
            if (widget && widget->passwordLineEdit->text() != value) {
                QSignalBlocker blocker(widget->passwordLineEdit);
                widget->passwordLineEdit->setText(value);
            }
            emit passwordChanged(value);

            hostChange();
        }

        QString getCustomCommand() const { return m_customPJLinkCommand; }
        void setCustomCommand(const QString &value) {
            if (m_customPJLinkCommand == value) return;
            m_customPJLinkCommand = value;
            if (widget && widget->customCommandLineEdit->text() != value) {
                QSignalBlocker blocker(widget->customCommandLineEdit);
                widget->customCommandLineEdit->setText(value);
            }
            emit customCommandChanged(value);

        }

    public slots:
        /**
     * @brief 接收TCP消息并解析PJLink协议
     * @param msg 接收到的消息数据
     */
    void recMsg(const QVariantMap &msg)
    {
        if (msg.contains("default")) {
            QByteArray rawData = msg["default"].toByteArray();
            QString response = QString::fromUtf8(rawData).trimmed();
            parsePJLinkMessage(rawData);
            // 解析PJLink响应
            if (response.startsWith("PJLINK ")) {
                handlePJLinkResponse(response);
            }
        }
    }

        /**
         * @brief 连接状态改变处理
         * @param isReady 连接状态
         */
        void onConnectionStatusChanged(const bool &isReady)
        {
            m_connectionStatus = std::make_shared<VariableData>(isReady);
            setConnected(isReady);
            
            // 根据连接状态控制心跳定时器
            if (isReady) {
                m_heartbeatTimer->start();
                QtNodes::NodeValidationState state;
                setValidatonState(state);
            } else {
                QtNodes::NodeValidationState state;
                state._state = QtNodes::NodeValidationState::State::Error;
                state._stateMessage = QStringLiteral("Connection error");
                setValidatonState(state);
                m_heartbeatTimer->stop();
            }
            Q_EMIT dataUpdated(0);
        }

        /**
         * @brief 主机或端口改变时重新连接
         */
        void hostChange()
        {
            m_isAuthenticated = false;
            m_randomKey.clear();
            m_authHash.clear();

            // 重新连接TCP服务器
            emit connectTCPServer(m_host, m_port);

        }

    private Q_SLOTS:
        void onGlobalEvent(const GlobalEvent& ev) {
            if (ev.kind != GlobalEventKind::Command) return;
            QString localPath = ev.address.mid(ev.address.lastIndexOf("/") + 1);
            
            if (localPath == "host") {
                setHost(ev.payload.toString());
            } else if (localPath == "port") {
                setPort(ev.payload.toInt());
            } else if (localPath == "password") {
                setPassword(ev.payload.toString());
            } else if (localPath == "customCommand") {
                setCustomCommand(ev.payload.toString());
            } else if (localPath == "powerOn") {
                if (!ev.payload.isValid() || ev.payload.toBool()) {
                    setPowerOn(true);
                }
            } else if (localPath == "powerOff") {
                if (!ev.payload.isValid() || ev.payload.toBool()) {
                    setPowerOff(true);
                }
            } else if (localPath == "muteOn") {
                if (!ev.payload.isValid() || ev.payload.toBool()) {
                    setMuteOn(true);
                }
            } else if (localPath == "muteOff") {
                if (!ev.payload.isValid() || ev.payload.toBool()) {
                    setMuteOff(true);
                }
            } else if (localPath == "custom") {
                if (ev.payload.metaType().id() == QMetaType::QString) {
                    const QString cmd = ev.payload.toString();
                    if (!cmd.isEmpty()) {
                        sendCustomPJLinkCommand(cmd);
                        return;
                    }
                }
                if (!ev.payload.isValid() || ev.payload.toBool()) {
                    setSendCustom(true);
                }
            }
        }

    signals:
        /**
         * @brief 停止TCP客户端信号
         */
        void stopTCPClient();
        
        /**
         * @brief 连接TCP服务器信号
         * @param host 主机地址
         * @param port 端口号
         */
        void connectTCPServer(const QString &host, int port);

        void hostChanged(const QString &host);
        void portChanged(int port);
        void passwordChanged(const QString &password);
        void customCommandChanged(const QString &value);

        void connectedChanged(bool value);
        void powerOnChanged(bool value);
        void powerOffChanged(bool value);
        void muteOnChanged(bool value);
        void muteOffChanged(bool value);
        void sendCustomChanged(bool value);

    private:
        
        /**
         * @brief 创建PJLink协议数据包
         * @param jsonData JSON数据
         * @return 完整的PJLink数据包
         */
        QByteArray createPJLinkPacket(const QByteArray &jsonData)
        {
            QByteArray packet;
            QDataStream stream(&packet, QIODevice::WriteOnly);
            stream.setByteOrder(QDataStream::LittleEndian);
            
            return packet;
        }

        /**
     * @brief 发送心跳包
     */
    void sendHeartbeat()
    {
        // 发送电源状态查询作为心跳
        if (m_isAuthenticated) {
            sendPJLinkCommand("POWR", "?");
        }
    }
/**
     * @brief 处理PJLink协议响应
     * @param response 服务器响应字符串
     */
    void handlePJLinkResponse(const QString &response)
    {
        // PJLink greeting frame: "PJLINK <auth-flag> [random-key]\r"
        //   flag "0"    -> no authentication required (2 parts, e.g. "PJLINK 0")
        //   flag "1"    -> password required (3 parts, "PJLINK 1 <8-char-key>")
        //   flag "ERRA" -> projector rejected authentication (2 parts)
        QStringList parts = response.split(' ', Qt::SkipEmptyParts);
        if (parts.size() < 2 || parts[0] != "PJLINK") {
            return;
        }

        const QString authFlag = parts[1];
        if (authFlag == "0") {
            // No authentication: reset any stale hash/key, then mark authenticated.
            m_randomKey.clear();
            m_authHash.clear();
            m_isAuthenticated = true;
            qDebug() << "PJLink: no password authentication required";
        } else if (authFlag == "1") {
            // Authentication required: parts[2] is the 8-char random key.
            if (parts.size() >= 3 && parts[2].length() == 8) {
                m_randomKey = parts[2];
                performAuthentication();
            } else {
                m_isAuthenticated = false;
                qWarning() << "PJLink: malformed authentication greeting, random key missing";
            }
        } else if (authFlag == "ERRA") {
            // Projector rejected the previous authentication (wrong password).
            m_isAuthenticated = false;
            m_authHash.clear();
            qWarning() << "PJLink: authentication rejected by projector (ERRA)";
        }
    }
    
    /**
     * @brief 执行密码认证
     */
    void performAuthentication()
    {
        if (m_password.isEmpty()) {
            qDebug() << "PJLink: empty password, skipping authentication";
            return;
        }
        
        // 根据PJLink规范生成MD5哈希
        QString authString = m_randomKey + m_password;
        QByteArray hash = QCryptographicHash::hash(authString.toUtf8(), QCryptographicHash::Md5);
        QString hashHex = hash.toHex();
        
        m_authHash = hashHex;
        m_isAuthenticated = true;
        
        qDebug() << "PJLink: authentication done, hash:" << hashHex;
    }
    
    /**
     * @brief 发送PJLink指令
     * @param command 指令名称（如POWR、AVMT等）
     * @param parameter 指令参数
     */
    void sendPJLinkCommand(const QString &command, const QString &parameter)
    {
        if (!client || !m_isAuthenticated) {
            qDebug() << "PJLink: not connected or not authenticated, cannot send command";
            return;
        }
        
        QString pjlinkCommand;
        
        // 根据认证状态构建指令
        if (m_authHash.isEmpty()) {
            // 无密码认证：格式为 %1<command> <parameter>\r
            pjlinkCommand = QString("%1") + command + " " + parameter + "\r";
        } else {
            // 有密码认证：格式为 <md5>%1<command> <parameter>\r
            pjlinkCommand = m_authHash + "%1" + command + " " + parameter + "\r";
        }

        // 发送指令
        QByteArray commandData = pjlinkCommand.toUtf8();
        client->sendMessage(commandData.toHex(), 0); // 0表示HEX格式
     
    }
    /**
     * @brief 发送自定义PJLink指令
     * @param command 完整的指令字符串，格式为"指令 参数"
     * 将指令按空格分割，第一部分作为指令，第二部分作为参数发送
     */
    void sendCustomPJLinkCommand(const QString &command) {
        setCustomCommand(command);
        // 按空格分割指令
        QStringList parts = command.split(' ', Qt::SkipEmptyParts);
        
        if (parts.size() >= 2) {
            // 如果有至少两个部分，第一位作为指令，第二位作为参数
            QString cmd = parts[0];
            QString param = parts[1];
            // widget->customCommandLineEdit->setText(command); // Handled by setCustomCommand
            sendPJLinkCommand(cmd, param);
        } else if (parts.size() == 1) {
            // 如果只有一个部分，作为指令发送，参数为空
            QString cmd = parts[0];
            // widget->customCommandLineEdit->setText(cmd); // Handled by setCustomCommand
            sendPJLinkCommand(cmd, "");
        } else {
            // 如果指令为空或无效
            qDebug() << "invalid PJLink command:" << command;
        }
    }
    /**
     * @brief 解析PJLink消息协议
     * @param data 原始消息数据
     */
    void parsePJLinkMessage(const QByteArray &data)
    {
        QString message = QString::fromUtf8(data);
        m_connectionStatus= std::make_shared<VariableData>(message);
        Q_EMIT dataUpdated(0);
    }
    private:
        PJLinkInterface *widget = new PJLinkInterface();
        TcpClient *client = new TcpClient();
        QTimer *m_heartbeatTimer;  // 心跳定时器
        bool m_isAuthenticated;        // 认证状态
        QString m_randomKey;           // 服务器返回的随机密钥
        QString m_authHash;            // MD5认证哈希值
        // 数据成员 - 只保留需要的一个输入和一个输出
        std::shared_ptr<VariableData> m_inData;
        std::shared_ptr<VariableData> m_connectionStatus;  // 连接状态输出
        QString m_customPJLinkCommand;
        QString m_host;
        int m_port;
        QString m_password;

        bool m_connected = false;
        bool m_powerOn = false;
        bool m_powerOff = false;
        bool m_muteOn = false;
        bool m_muteOff = false;
        bool m_sendCustom = false;
    };

}
