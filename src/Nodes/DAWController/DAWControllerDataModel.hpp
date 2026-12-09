#pragma once

#include <QCoreApplication>
#include <algorithm>

#include <QtCore/QObject>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonParseError>
#include <QtCore/QByteArray>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QSignalBlocker>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QNetworkProxy>

#include "Common/DataTypes/NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include "DAWControllerInterface.hpp"
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QListWidgetItem>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QLabel>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QVBoxLayout>
#include <QtWidgets/QWidget>
#include <QtCore/qglobal.h>
#include "PluginDefinition.hpp"
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "StatusContainer/GlobalEventBus.hpp"
using QtNodes::ConnectionPolicy;
using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
class QLineEdit;

using namespace NodeDataTypes;
using namespace QtNodes;
namespace Nodes
{
    class DAWControllerNode : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(QString host READ host WRITE setHost NOTIFY hostChanged)
        Q_PROPERTY(bool connected READ connected NOTIFY connectedChanged)

        static constexpr int kPollIntervalMs = 2000;
        static constexpr int kRolePlayerId = Qt::UserRole;
        static constexpr int kRoleIndex = Qt::UserRole + 1;
        static constexpr int kDefaultPort = 2004;
        static constexpr int kOnDemandButtons = 8;

    public:
        /**
         * @brief 点播播放器单个按钮的状态
         */
        struct ButtonState
        {
            int num = 0;        // API 中的 button_num（1 起）
            QString name;       // 绑定的音频文件名
            QString path;       // 绑定的音频文件路径
            bool playing = false;
        };

        /**
         * @brief 播放器信息结构体
         *
         * 两类播放器：
         *  - 普通播放器（type=bgm/message）：整体一个 play/stop 通道（+bgm 的 prev/next）；
         *  - 点播播放器（type=notice）：8 个按钮通道，控制指令必须携带 button_num（1 起）。
         */
        struct PlayerInfo
        {
            int id = -1;
            QString name;
            QString type;
            bool enable = false;
            int sort = 0;
            bool onDemand = false;      // 是否点播（notice）播放器
            bool playing = false;       // playback.playing（普通播放器整体状态）
            QString status;             // playback.status
            QString currentName;        // playback.current_name
            qint64 currentTime = 0;     // playback.current_time（秒）
            qint64 totalTime = 0;       // playback.total_time（秒）
            QVector<ButtonState> buttons;   // 点播播放器的按钮状态
            int baseChannel = 0;        // 运行期：该播放器首个通道在全局通道表中的下标

            int channelCount() const { return onDemand ? qMax(buttons.size(), kOnDemandButtons) : 1; }
        };

        /**
         * @brief 通道引用：把扁平的端口序号映射回 播放器 + 按钮索引
         *
         * buttonIndex = -1 表示普通播放器的整体通道；>=0 表示点播按钮（0 起，指令发 button_num+1）
         */
        struct ChannelRef
        {
            int playerIndex = -1;
            int buttonIndex = -1;
        };

        /**
         * @brief 构造函数，初始化DAW控制器节点
         *
         * - 每 2 秒 GET /api/daily/playlist 获取当天播放列表（轮询+保活，含播放进度与按钮状态）
         * - 控制指令全部走 POST /api/player/control（JSON：name/operate[/button_num]）
         * - 端口数量由播放列表按"通道"驱动（不可手动编辑）：
         *   普通播放器 1 通道，点播播放器 8 通道；In=Out=通道总数
         * - 输入端口写 true=PLAY / false=STOP；每次写入都发令
         */
        DAWControllerNode(){
            InPortCount = 0;
            OutPortCount = 0;
            CaptionVisible = true;
            PortEditable = false;
            Caption = "FT-DAWController";
            WidgetEmbeddable = false;
            Resizable = true;

            m_inData = std::make_shared<VariableData>();
            m_outData = std::make_shared<VariableData>();

            m_networkManager = new QNetworkAccessManager(this);
            m_networkManager->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
            connect(m_networkManager, &QNetworkAccessManager::finished,
                    this, &DAWControllerNode::onNetworkReplyFinished);

            m_pollTimer = new QTimer(this);
            m_pollTimer->setInterval(kPollIntervalMs);
            connect(m_pollTimer, &QTimer::timeout, this, &DAWControllerNode::fetchPlayers);

            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "host";
                b.control = widget->hostEdit;
                AbstractDelegateModel::registerExternalBinding("/host", this, b);
            }
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "connected";
                b.control=widget->connectionStatusLabel;
                AbstractDelegateModel::registerExternalBinding("/connected", this, b);
            }

            connect(widget->hostEdit, &QLineEdit::editingFinished, this, [=](){
                setHost(widget->hostEdit->text().trimmed());
                fetchPlayers();
            });

            connect(widget->refreshButton, &QPushButton::clicked, this, [=](){
                fetchPlayers();
            });

            connect(widget->stopAllButton, &QPushButton::clicked, this, [=](){
                stopAllPlayers();
            });

            connect(this, &DAWControllerNode::hostChanged, this, [=](const QString &host){
                if (widget && widget->hostEdit) {
                    const QSignalBlocker blocker(widget->hostEdit);
                    widget->hostEdit->setText(host);
                }
            });

            widget->updateConnectionStatus(false);
        }

        /**
         * @brief 析构函数，清理资源
         *
         * 清理顺序（避免悬垂回调、双释放与 destroyed wildcard 告警）：
         *   1. 停止轮询定时器（this 子对象，父析构会自动 delete，这里只停，避免 deleteLater 双释放）
         *   2. QNetworkAccessManager → finished 信号 → this 的具体槽逐条断开，不 deleteLater（父子链会管）
         *   3. 取消 GlobalEventBus 中本对象所有订阅
         *   4. 其他由 QObject 父子链 + 智能指针自动清理
         */
        ~DAWControllerNode(){
            if (m_pollTimer) {
                m_pollTimer->stop();
            }

            if (m_networkManager) {
                QObject::disconnect(m_networkManager, &QNetworkAccessManager::finished,
                                    this, &DAWControllerNode::onNetworkReplyFinished);
                m_networkManager = nullptr;
            }

            if (auto *bus = GlobalEventBus::instance()) {
                bus->unsubscribe(this);
            }

            // 注：不做 wildcard 形式的 disconnect，避免 Qt 扫到 destroyed 内连时告警；
            // widget 上的 lambda 都以 this 为 receiver，销毁时 Qt 会自动清理连接项。
        }

    public:
        QString host() const { return m_host; }
        bool connected() const { return m_connected; }

        /**
         * @brief 获取端口数据类型
         */
        NodeDataType dataType(PortType portType, PortIndex portIndex) const override
        {
            Q_UNUSED(portIndex)
            Q_UNUSED(portType)
            return VariableData().type();
        }

        /**
         * @brief 获取端口标题（按通道命名：普通播放器=名称，点播=名称·按钮N）
         */
        QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
        {
            const int i = static_cast<int>(portIndex);
            if (i < 0) {
                return {};
            }
            if (i < m_channels.size()) {
                const auto &ref = m_channels[i];
                if (ref.playerIndex >= 0 && ref.playerIndex < m_players.size()) {
                    const auto &pl = m_players[ref.playerIndex];
                    if (pl.onDemand) {
                        return QStringLiteral("[%1] %2·按钮%3").arg(i).arg(pl.name).arg(ref.buttonIndex + 1);
                    }
                    return QStringLiteral("[%1] %2").arg(i).arg(pl.name);
                }
            }
            return QStringLiteral("[%1] —").arg(i);
        }

        /**
         * @brief 获取端口连接策略
         */
        ConnectionPolicy portConnectionPolicy(PortType portType, PortIndex) const override
        {
            return (portType == PortType::In || portType == PortType::Out)
                ? ConnectionPolicy::Many
                : ConnectionPolicy::One;
        }

        /**
         * @brief 获取输出数据
         *
         * 每个输出端口 i 输出对应通道的播放布尔状态：
         * 普通播放器=playback.playing；点播播放器=playback.buttons[j].playing。
         */
        std::shared_ptr<NodeData> outData(PortIndex const portIndex) override
        {
            const int i = static_cast<int>(portIndex);
            if (i < 0 || i >= static_cast<int>(OutPortCount)) {
                return nullptr;
            }
            ensureChannelCaches();
            if (i >= m_statusOutputs.size()) {
                m_statusOutputs.resize(static_cast<int>(OutPortCount));
            }
            if (!m_statusOutputs[i]) {
                m_statusOutputs[i] = std::make_shared<VariableData>(QVariant(channelPlayingAt(i)));
            }
            return m_statusOutputs[i];
        }

        /**
         * @brief 设置输入数据
         *
         * 端口每次写入都发令：true=PLAY，false=STOP（不因本地已勾选而吞掉），
         * 便于 Trigger 再次 true 重播同一个通道。
         */
        void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override
        {
            auto var = std::dynamic_pointer_cast<VariableData>(data);
            if (!var) {
                return;
            }
            const int i = static_cast<int>(portIndex);
            if (i < 0 || i >= static_cast<int>(InPortCount)) {
                return;
            }
            ensureChannelCaches();
            const bool playing = toBool(*var);
            setDesiredPlaying(i, playing, true, false);
        }

        /**
         * @brief 获取嵌入式控件
         */
        QWidget *embeddedWidget() override
        {
            return widget;
        }

        /**
         * @brief 保存节点配置
         */
        QJsonObject save() const override
        {
            QJsonObject values;
            values[QStringLiteral("host")] = m_host;

            QJsonObject modelJson = NodeDelegateModel::save();
            modelJson[QStringLiteral("values")] = values;
            return modelJson;
        }

        /**
         * @brief 加载节点配置
         */
        void load(const QJsonObject &p) override
        {
            const QJsonValue v = p.value(QStringLiteral("values"));
            if (!v.isObject()) {
                return;
            }
            const QJsonObject values = v.toObject();

            const QString loadedHost = values.value(QStringLiteral("host")).toString();
            // 兼容旧字段
            const QString legacyIp = values.value(QStringLiteral("IP")).toString();
            const QString legacyCmd = values.value(QStringLiteral("Command")).toString();
            const QString legacyPort = values.value(QStringLiteral("port")).toString();
            Q_UNUSED(legacyCmd)
            Q_UNUSED(legacyPort)

            if (!legacyIp.isEmpty() && loadedHost.isEmpty()) {
                setHost(legacyIp);
            } else {
                setHost(loadedHost);
            }
        }

    public slots:
        void setHost(const QString& host)
        {
            if (m_host == host) {
                return;
            }
            m_host = host;
            {
                QSignalBlocker blocker(widget->hostEdit);
                widget->hostEdit->setText(host);
            }
            // 换主机时丢掉旧请求，避免连错地址的失败回调
            ++m_networkEpoch;
            m_pendingPoll = false;
            m_pollFailStreak = 0;
            Q_EMIT hostChanged(host);
        }

        void onGlobalEvent(const GlobalEvent& ev)
        {
            if (ev.kind != GlobalEventKind::Command) {
                return;
            }

            const QString addrHost = makeFullOscAddress("/host");
            if (ev.address == addrHost) {
                setHost(ev.payload.toString());
                fetchPlayers();
            }
        }

    Q_SIGNALS:
        void hostChanged(const QString& host);
        void connectedChanged(bool connected);

     protected:
        /**
         * 函数级注释：模型就绪后订阅全局事件总线并启动轮询
         */
        void afterModelReady() override
        {
            GlobalEventBus::instance()->subscribe(
                makeFullOscAddress("/host"),
                this,
                SLOT(onGlobalEvent(GlobalEvent))
            );
            m_pollTimer->start();
            QTimer::singleShot(0, this, &DAWControllerNode::fetchPlayers);
        }

        void setConnected(bool ready)
        {
            if (m_connected == ready) {
                return;
            }
            m_connected = ready;
            if (widget) {
                widget->updateConnectionStatus(ready);
            }
            Q_EMIT connectedChanged(ready);
        }

    private slots:
        /**
         * @brief 发送HTTP GET请求获取当天播放列表
         */
        void fetchPlayers()
        {
            if (m_pendingPoll) {
                return;
            }
            const QUrl url = buildApiUrl(QStringLiteral("/api/daily/playlist"));
            if (!url.isValid() || url.host().isEmpty()) {
                setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "主机地址无效"));
                return;
            }

            QNetworkRequest request(url);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
            request.setTransferTimeout(5000);
#endif
            m_pendingPoll = true;
            if (!m_httpConnected) {
                setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "正在请求 %1 ...").arg(url.toString()));
            }

            QNetworkReply *reply = m_networkManager->get(request);
            reply->setProperty(kEpochProperty, m_networkEpoch);
            reply->setProperty(kContextProperty, QStringLiteral("poll"));
        }

        /**
         * @brief 处理HTTP响应（poll=列表轮询 / control=控制指令回执）
         */
        void onNetworkReplyFinished(QNetworkReply *reply)
        {
            const QString context = reply->property(kContextProperty).toString();
            const int replyEpoch = reply->property(kEpochProperty).toInt();
            const auto error = reply->error();
            const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QString errorString = reply->errorString();

            // 过期 / 主动 abort：静默丢弃（含换主机后迟到的 timeout）
            if (replyEpoch != m_networkEpoch
                || error == QNetworkReply::OperationCanceledError) {
                reply->deleteLater();
                return;
            }

            if (context == QLatin1String("poll")) {
                m_pendingPoll = false;
                if (error != QNetworkReply::NoError) {
                    ++m_pollFailStreak;
                    if (!m_httpConnected || m_pollFailStreak >= 2) {
                        const bool wasConnected = m_httpConnected;
                        m_httpConnected = false;
                        if (wasConnected) {
                            setConnected(false);
                        }
                        setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "请求失败: %1 (HTTP %2)").arg(errorString).arg(httpStatus));
                    }
                    reply->deleteLater();
                    return;
                }
                m_pollFailStreak = 0;
                const bool wasConnected = m_httpConnected;
                const int prevChannels = m_channels.size();
                const QByteArray body = reply->isOpen() ? reply->readAll() : QByteArray();
                reply->deleteLater();

                QJsonParseError parseError;
                const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
                if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
                    setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "JSON 解析失败: %1").arg(parseError.errorString()));
                    return;
                }

                const QJsonObject obj = doc.object();
                if (!wasConnected) {
                    m_httpConnected = true;
                    setConnected(true);
                }
                applyPlaylist(parsePlaylist(obj));
                if (!wasConnected || prevChannels != m_channels.size()) {
                    setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "已加载 %1 个播放器 / %2 个通道").arg(m_players.size()).arg(m_channels.size()));
                }
                return;
            }

            if (context == QLatin1String("control")) {
                const QString desc = reply->property(kDescProperty).toString();
                if (error != QNetworkReply::NoError) {
                    setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "指令发送失败: %1 (%2)").arg(desc, errorString));
                } else {
                    const QByteArray body = reply->isOpen() ? reply->readAll() : QByteArray();
                    QJsonParseError parseError;
                    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
                    QString message;
                    bool ok = (httpStatus >= 200 && httpStatus < 300);
                    if (doc.isObject()) {
                        const QJsonObject obj = doc.object();
                        if (obj.contains(QLatin1String("code"))) {
                            ok = ok && (obj.value(QLatin1String("code")).toInt() == 0);
                        }
                        message = obj.value(QLatin1String("message")).toString();
                    }
                    if (ok) {
                        setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "已执行: %1").arg(desc));
                    } else {
                        setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "指令被拒绝: %1 (HTTP %2 %3)").arg(desc).arg(httpStatus).arg(message));
                    }
                }
                reply->deleteLater();
                // 发送后 300ms 自动补一次列表刷新以尽快同步状态
                QTimer::singleShot(300, this, &DAWControllerNode::fetchPlayers);
                return;
            }

            reply->deleteLater();
        }

    private:
        /**
         * @brief 清洗主机字符串（去 scheme/路径/端口），并构造 API URL（端口固定 2004）
         */
        QUrl buildApiUrl(const QString &path) const
        {
            QString hostStr = m_host.trimmed();
            if (hostStr.isEmpty()) {
                hostStr = QStringLiteral("127.0.0.1");
            }
            if (hostStr.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) {
                hostStr = hostStr.mid(7);
            } else if (hostStr.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
                hostStr = hostStr.mid(8);
            }
            const int slash = hostStr.indexOf(QLatin1Char('/'));
            if (slash >= 0) {
                hostStr = hostStr.left(slash);
            }
            // 端口固定 2004；hostStr 若带 IP:Port 则仅取 IP 部分
            const int colon = hostStr.lastIndexOf(QLatin1Char(':'));
            if (colon > 0) {
                bool ok = false;
                const int parsed = hostStr.mid(colon + 1).toInt(&ok);
                if (ok && parsed > 0 && parsed <= 65535) {
                    hostStr = hostStr.left(colon);
                }
            }
            if (hostStr.startsWith(QLatin1Char('[')) && hostStr.endsWith(QLatin1Char(']'))) {
                hostStr = hostStr.mid(1, hostStr.size() - 2);
            }
            QUrl url;
            url.setScheme(QStringLiteral("http"));
            url.setHost(hostStr);
            url.setPort(kDefaultPort);
            url.setPath(path);
            return url;
        }

        /**
         * @brief 解析 /api/daily/playlist 的 JSON
         *
         * 兼容两种包络：{code,data:{players:[...]},...} 与顶层直接含 players。
         */
        QVector<PlayerInfo> parsePlaylist(const QJsonObject &json) const
        {
            QVector<PlayerInfo> items;
            QJsonObject data = json;
            if (json.contains(QLatin1String("data")) && json.value(QLatin1String("data")).isObject()) {
                data = json.value(QLatin1String("data")).toObject();
            }
            const QJsonArray arr = data.value(QStringLiteral("players")).toArray();
            items.reserve(arr.size());
            int count = 0;
            for (const QJsonValue &val : arr) {
                if (!val.isObject()) {
                    continue;
                }
                const QJsonObject obj = val.toObject();
                PlayerInfo info;
                info.id = obj.value(QStringLiteral("id")).toInt(-1);
                info.name = obj.value(QStringLiteral("name")).toString();
                info.type = obj.value(QStringLiteral("type")).toString();
                info.status = obj.value(QStringLiteral("status")).toString();
                info.enable = obj.value(QStringLiteral("enable")).toBool(false);
                info.sort = obj.value(QStringLiteral("sort")).toInt(count);

                const QJsonObject playback = obj.value(QStringLiteral("playback")).toObject();
                info.status = playback.value(QStringLiteral("status")).toString();
                info.playing = playback.value(QStringLiteral("playing")).toBool(false)
                               || isPlayingStatus(info.status);
                info.currentName = playback.value(QStringLiteral("current_name")).toString();
                info.currentTime = qint64(playback.value(QStringLiteral("current_time")).toDouble());
                info.totalTime = qint64(playback.value(QStringLiteral("total_time")).toDouble());

                // 点播按钮：优先 playback.buttons，缺失时回退解析 files[].button_num
                const QJsonArray btns = playback.value(QStringLiteral("buttons")).toArray();
                for (const QJsonValue &bv : btns) {
                    if (!bv.isObject()) {
                        continue;
                    }
                    const QJsonObject bo = bv.toObject();
                    ButtonState bs;
                    bs.num = bo.value(QStringLiteral("button_num")).toInt(0);
                    bs.name = bo.value(QStringLiteral("name")).toString();
                    bs.path = bo.value(QStringLiteral("path")).toString();
                    bs.playing = bo.value(QStringLiteral("playing")).toBool(false);
                    if (bs.num > 0) {
                        info.buttons.push_back(bs);
                    }
                }
                if (info.buttons.isEmpty()) {
                    const QJsonArray files = obj.value(QStringLiteral("files")).toArray();
                    for (const QJsonValue &fv : files) {
                        if (!fv.isObject()) {
                            continue;
                        }
                        const QJsonObject fo = fv.toObject();
                        const int num = fo.value(QStringLiteral("button_num")).toInt(0);
                        if (num <= 0) {
                            // button_num 为 null/0 时（普通播放器）跳过
                            continue;
                        }
                        ButtonState bs;
                        bs.num = num;
                        bs.name = fo.value(QStringLiteral("name")).toString();
                        bs.path = fo.value(QStringLiteral("path")).toString();
                        info.buttons.push_back(bs);
                    }
                }
                std::sort(info.buttons.begin(), info.buttons.end(), [](const ButtonState &a, const ButtonState &b) {
                    return a.num < b.num;
                });

                if (info.name.isEmpty()) {
                    info.name = QStringLiteral("Player %1").arg(info.id);
                }
                info.onDemand = (info.type == QLatin1String("notice")) || !info.buttons.isEmpty();
                if (info.id >= 0) {
                    items.push_back(info);
                    ++count;
                }
            }

            std::sort(items.begin(), items.end(), [](const PlayerInfo &a, const PlayerInfo &b) {
                if (a.sort != b.sort) {
                    return a.sort < b.sort;
                }
                return a.id < b.id;
            });
            return items;
        }

        /**
         * @brief 应用新播放列表：驱动端口数量变化 + 刷新 UI + 发布输出
         *
         * - 通道总数 = Σ(普通播放器 1 + 点播播放器按钮数)；In = Out = 通道总数
         * - 列表结构（id/type/按钮数）不变时仅原地刷新，避免整表重建闪烁
         */
        void applyPlaylist(QVector<PlayerInfo> items)
        {
            int acc = 0;
            for (auto &pl : items) {
                pl.baseChannel = acc;
                acc += pl.channelCount();
            }
            const int newCount = acc;

            const int oldIn = static_cast<int>(InPortCount);
            const int oldOut = static_cast<int>(OutPortCount);
            const int newIn = newCount;
            const int newOut = newCount;

            if (oldIn != newIn) {
                if (newIn > oldIn) {
                    Q_EMIT portsAboutToBeInserted(PortType::In,
                        static_cast<PortIndex>(oldIn),
                        static_cast<PortIndex>(newIn - 1));
                    InPortCount = static_cast<unsigned int>(newIn);
                    Q_EMIT portsInserted();
                } else {
                    Q_EMIT portsAboutToBeDeleted(PortType::In,
                        static_cast<PortIndex>(newIn),
                        static_cast<PortIndex>(oldIn - 1));
                    InPortCount = static_cast<unsigned int>(newIn);
                    Q_EMIT portsDeleted();
                }
            }

            if (oldOut != newOut) {
                if (newOut > oldOut) {
                    Q_EMIT portsAboutToBeInserted(PortType::Out,
                        static_cast<PortIndex>(oldOut),
                        static_cast<PortIndex>(newOut - 1));
                    OutPortCount = static_cast<unsigned int>(newOut);
                    Q_EMIT portsInserted();
                } else {
                    Q_EMIT portsAboutToBeDeleted(PortType::Out,
                        static_cast<PortIndex>(newOut),
                        static_cast<PortIndex>(oldOut - 1));
                    OutPortCount = static_cast<unsigned int>(newOut);
                    Q_EMIT portsDeleted();
                }
            }

            m_players = items;
            m_channels.clear();
            for (int p = 0; p < m_players.size(); ++p) {
                const auto &pl = m_players[p];
                if (pl.onDemand) {
                    for (int j = 0; j < pl.channelCount(); ++j) {
                        m_channels.push_back(ChannelRef{p, j});
                    }
                } else {
                    m_channels.push_back(ChannelRef{p, -1});
                }
            }

            ensureChannelCaches();
            ensureDesiredSize(newCount);

            const QString key = structureKeyOf(m_players);
            if (key == m_structureKey
                && m_rowRefs.size() == newCount
                && widget->playlistWidget->count() == newCount) {
                refreshRowsInPlace();
            } else {
                m_structureKey = key;
                rebuildPlaylistWidget();
            }
            publishAllStatusOutputs();
        }

        /**
         * @brief 结构指纹：id/type/按钮数任一变化即触发列表重建
         */
        static QString structureKeyOf(const QVector<PlayerInfo> &items)
        {
            QString key;
            for (const auto &pl : items) {
                key += QStringLiteral("%1:%2:%3;").arg(pl.id).arg(pl.type).arg(pl.channelCount());
            }
            return key;
        }

        /**
         * @brief 重建播放列表UI控件（每通道一行）
         *
         * 普通通道行：[播放/停止] [ID] [播放器名] [状态/进度]
         * 点播按钮行：[播放/停止] [ID·N] [绑定文件名（未配置则显示 播放器名·按钮N）] [状态]
         */
        void rebuildPlaylistWidget()
        {
            QSignalBlocker blocker(widget->playlistWidget);
            widget->playlistWidget->clear();
            m_rowRefs.clear();
            m_rowRefs.resize(m_channels.size());

            for (int i = 0; i < m_channels.size(); ++i) {
                const ChannelRef &ref = m_channels[i];
                if (ref.playerIndex < 0 || ref.playerIndex >= m_players.size()) {
                    continue;
                }
                const auto &pl = m_players[ref.playerIndex];
                const bool playing = channelPlayingAt(i);

                auto *item = new QListWidgetItem(widget->playlistWidget);
                item->setData(kRolePlayerId, pl.id);
                item->setData(kRoleIndex, i);

                auto *row = new QWidget(widget->playlistWidget);
                auto *rowLayout = new QHBoxLayout(row);
                rowLayout->setContentsMargins(4, 2, 4, 2);
                rowLayout->setSpacing(6);

                auto *toggleBtn = new QPushButton(row);
                toggleBtn->setProperty("playerChannel", i);
                toggleBtn->setCheckable(true);
                toggleBtn->setFixedSize(24, 24);
                toggleBtn->setIconSize(QSize(16, 16));
                toggleBtn->setFlat(true);
                toggleBtn->setFocusPolicy(Qt::NoFocus);
                toggleBtn->setStyleSheet(QStringLiteral(
                    "QPushButton {"
                    "  background: transparent;"
                    "  border: none;"
                    "  padding: 0px;"
                    "}"
                    "QPushButton:hover {"
                    "  background: rgba(255,255,255,20);"
                    "  border-radius: 3px;"
                    "}"
                    "QPushButton:checked {"
                    "  background: transparent;"
                    "  border: none;"
                    "}"));
                applyPlayButtonVisual(toggleBtn, playing);
                connect(toggleBtn, &QPushButton::toggled, this,
                    [this, i](bool checked) {
                        if (QPushButton *btn = qobject_cast<QPushButton *>(sender())) {
                            applyPlayButtonVisual(btn, checked);
                        }
                        setDesiredPlaying(i, checked, true, true);
                    });
                m_rowRefs[i].toggle = toggleBtn;
                rowLayout->addWidget(toggleBtn);

                auto *idLabel = new QLabel(pl.onDemand
                    ? QStringLiteral("[%1·%2]").arg(pl.id).arg(ref.buttonIndex + 1)
                    : QStringLiteral("[%1]").arg(pl.id), row);
                idLabel->setStyleSheet(QStringLiteral("color: #888; min-width: 40px;"));
                idLabel->setToolTip(playerTooltip(ref.playerIndex));

                auto *nameLabel = new QLabel(channelLabelText(ref, pl), row);
                nameLabel->setToolTip(channelTooltip(i));

                rowLayout->addWidget(idLabel);
                rowLayout->addWidget(nameLabel, 1);
                row->setLayout(rowLayout);

                item->setSizeHint(row->sizeHint());
                widget->playlistWidget->addItem(item);
                widget->playlistWidget->setItemWidget(item, row);
                applyRowBackground(item, playing, pl.enable);
            }
        }

        /**
         * @brief 结构不变时就地刷新各行状态（勾选图标、名称、底色），不重建控件
         */
        void refreshRowsInPlace()
        {
            for (int i = 0; i < m_channels.size() && i < m_rowRefs.size(); ++i) {
                const ChannelRef &ref = m_channels[i];
                if (ref.playerIndex < 0 || ref.playerIndex >= m_players.size()) {
                    continue;
                }
                const auto &pl = m_players[ref.playerIndex];
                const bool playing = channelPlayingAt(i);
                // 期望状态以设备真实状态为准（轮询周期性校正）
                ensureDesiredSize(i + 1);
                m_desiredPlaying[i] = playing;

                if (m_rowRefs[i].toggle) {
                    applyPlayButtonVisual(m_rowRefs[i].toggle, playing);
                }
                if (m_rowRefs[i].nameLabel) {
                    m_rowRefs[i].nameLabel->setText(channelLabelText(ref, pl));
                    m_rowRefs[i].nameLabel->setToolTip(channelTooltip(i));
                }
                if (QListWidgetItem *item = widget->playlistWidget->item(i)) {
                    applyRowBackground(item, playing, pl.enable);
                }
            }
        }

        /**
         * @brief 设置某通道期望播放状态；可选发送命令
         * @param channel 通道索引（与端口序号一致，从0起；点播按钮按序展开）
         * @param playing true=期望播放 false=期望停止
         * @param sendCommand 是否真正下发指令
         * @param requireChange 界面按钮：仅变化时发令；输入端口/OSC：每次写入都发令
         */
        void setDesiredPlaying(int channel, bool playing, bool sendCommand, bool requireChange = true)
        {
            if (channel < 0 || channel >= m_channels.size()) {
                return;
            }
            ensureDesiredSize(channel + 1);
            const bool changed = (m_desiredPlaying[channel] != playing);
            m_desiredPlaying[channel] = playing;
            // 乐观更新勾选；下一轮轮询会用设备真实状态校正
            syncListCheckbox(channel, playing);

            if (!sendCommand) {
                return;
            }
            if (requireChange && !changed) {
                return;
            }

            const ChannelRef &ref = m_channels[channel];
            if (ref.playerIndex < 0 || ref.playerIndex >= m_players.size()) {
                setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "序号 %1 无对应播放器").arg(channel));
                return;
            }
            const auto &pl = m_players[ref.playerIndex];
            const int buttonNum = (ref.buttonIndex >= 0) ? (ref.buttonIndex + 1) : -1;
            sendPlayerCommand(pl, playing ? QStringLiteral("play") : QStringLiteral("stop"), buttonNum);
        }

        /**
         * @brief 确保期望状态缓存至少 size 长度
         */
        void ensureDesiredSize(int size)
        {
            if (m_desiredPlaying.size() < size) {
                m_desiredPlaying.resize(size);
            }
        }

        /**
         * @brief 发送播放控制指令：POST /api/player/control
         *
         * 普通播放器：{"name":"...","operate":"play|stop"}；
         * 点播播放器：额外携带 "button_num"（1 起）；gain/stop_all 等由 postControl 透传。
         */
        void sendPlayerCommand(const PlayerInfo &pl, const QString &operate, int buttonNum = -1)
        {
            QJsonObject body;
            body.insert(QStringLiteral("name"), pl.name);
            body.insert(QStringLiteral("operate"), operate);
            if (buttonNum > 0) {
                body.insert(QStringLiteral("button_num"), buttonNum);
            }
            QString desc = QStringLiteral("%1 %2").arg(operate, pl.name);
            if (buttonNum > 0) {
                desc += QStringLiteral(" [按钮%1]").arg(buttonNum);
            }
            postControl(body, desc);
        }

        /**
         * @brief 停止当天全部播放器：{"operate":"stop_all"}
         */
        void stopAllPlayers()
        {
            QJsonObject body;
            body.insert(QStringLiteral("operate"), QStringLiteral("stop_all"));
            postControl(body, QCoreApplication::translate("Nodes::DAWControllerDataModel", "stop_all（全部播放器）"));
        }

        /**
         * @brief 通用控制指令 POST
         */
        void postControl(const QJsonObject &body, const QString &desc)
        {
            if (!m_networkManager) {
                setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "网络管理器未就绪"));
                return;
            }
            const QUrl url = buildApiUrl(QStringLiteral("/api/player/control"));
            if (!url.isValid() || url.host().isEmpty()) {
                setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "主机地址无效"));
                return;
            }
            QNetworkRequest request(url);
            request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
            request.setTransferTimeout(5000);
#endif
            const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
            QNetworkReply *reply = m_networkManager->post(request, payload);
            reply->setProperty(kEpochProperty, m_networkEpoch);
            reply->setProperty(kContextProperty, QStringLiteral("control"));
            reply->setProperty(kDescProperty, desc);
            setPollStatus(QCoreApplication::translate("Nodes::DAWControllerDataModel", "已发送: %1 ...").arg(desc));
        }

        /**
         * @brief 仅对齐内部缓存到当前 In/OutPortCount，绝不修改端口数量
         */
        void ensureChannelCaches()
        {
            const int inN = static_cast<int>(InPortCount);
            const int outN = static_cast<int>(OutPortCount);
            if (m_desiredPlaying.size() < inN) {
                m_desiredPlaying.resize(inN);
            }
            if (m_statusOutputs.size() < outN) {
                const int old = m_statusOutputs.size();
                m_statusOutputs.resize(outN);
                for (int i = old; i < outN; ++i) {
                    m_statusOutputs[i] = std::make_shared<VariableData>(QVariant(false));
                }
            }
        }

        /**
         * @brief 通道 i 当前是否播放中
         */
        bool channelPlayingAt(int channel) const
        {
            if (channel < 0 || channel >= m_channels.size()) {
                return false;
            }
            const ChannelRef &ref = m_channels[channel];
            if (ref.playerIndex < 0 || ref.playerIndex >= m_players.size()) {
                return false;
            }
            return channelPlayingOf(m_players[ref.playerIndex], ref.buttonIndex);
        }

        /**
         * @brief 播放器内按钮 j（0 起）是否播放中；普通播放器返回整体 playing
         */
        static bool channelPlayingOf(const PlayerInfo &pl, int buttonIndex)
        {
            if (!pl.onDemand) {
                return pl.playing;
            }
            return buttonIndex >= 0 && buttonIndex < pl.buttons.size() && pl.buttons[buttonIndex].playing;
        }

        /**
         * @brief 发布所有输出端口状态；仅当值发生变化时才发送 dataUpdated
         */
        void publishAllStatusOutputs()
        {
            const int n = static_cast<int>(OutPortCount);
            if (m_statusOutputs.size() < n) {
                m_statusOutputs.resize(n);
            }
            if (m_lastOutputValues.size() < n) {
                const int old = m_lastOutputValues.size();
                m_lastOutputValues.resize(n);
                // 新扩容的通道初始化为“未输出过”，首轮即便为 true 也推送一次
                for (int i = old; i < n; ++i) {
                    m_lastOutputValues[i] = !channelPlayingAt(i);
                }
            }
            for (int i = 0; i < n; ++i) {
                const bool playing = channelPlayingAt(i);
                if (i >= m_lastOutputValues.size() || m_lastOutputValues[i] != playing) {
                    if (m_lastOutputValues.size() <= i) {
                        m_lastOutputValues.resize(i + 1, false);
                    }
                    m_lastOutputValues[i] = playing;
                    m_statusOutputs[i] = std::make_shared<VariableData>(QVariant(playing));
                    Q_EMIT dataUpdated(static_cast<PortIndex>(i));
                }
            }
        }

        /**
         * @brief 同步单条列表切换按钮状态（channel 为通道序号，行与通道一一对齐）
         */
        void syncListCheckbox(int channel, bool checked)
        {
            if (channel < 0 || channel >= m_rowRefs.size()) {
                return;
            }
            QPushButton *btn = m_rowRefs[channel].toggle.data();
            if (!btn) {
                return;
            }
            {
                QSignalBlocker b(btn);
                btn->setChecked(checked);
            }
            applyPlayButtonVisual(btn, checked);
        }

        /**
         * @brief 行底色：播放中淡绿 / 启用未播淡蓝 / 其余透明
         */
        static void applyRowBackground(QListWidgetItem *item, bool playing, bool enable)
        {
            if (!item) {
                return;
            }
            if (playing) {
                item->setBackground(QColor(60, 160, 100, 50));
            } else if (enable) {
                item->setBackground(QColor(60, 100, 160, 30));
            } else {
                item->setBackground(Qt::transparent);
            }
        }

        /**
         * @brief 播放/停止切换按钮的图标与提示
         */
        static void applyPlayButtonVisual(QPushButton *btn, bool playing)
        {
            if (!btn) {
                return;
            }
            const QIcon playIcon(QStringLiteral(":/icons/icons/play.png"));
            const QIcon stopIcon(QStringLiteral(":/icons/icons/stop.png"));
            btn->setIcon(playing ? playIcon : stopIcon);
            btn->setToolTip(playing
                ? QCoreApplication::translate("Nodes::DAWControllerDataModel", "播放中，点击停止")
                : QCoreApplication::translate("Nodes::DAWControllerDataModel", "停止，点击播放"));
        }

        /**
         * @brief 通道行的名称标签文本（点播=绑定文件名，未配置则回退 播放器名·按钮N）
         */
        static QString channelLabelText(const ChannelRef &ref, const PlayerInfo &pl)
        {
            if (pl.onDemand) {
                const bool hasFile = ref.buttonIndex >= 0 && ref.buttonIndex < pl.buttons.size()
                                     && !pl.buttons[ref.buttonIndex].name.isEmpty();
                return hasFile
                    ? pl.buttons[ref.buttonIndex].name
                    : QStringLiteral("%1·按钮%2").arg(pl.name).arg(ref.buttonIndex + 1);
            }
            return pl.name;
        }

        /**
         * @brief 播放器行名称的悬停详情
         */
        QString playerTooltip(int p) const
        {
            if (p < 0 || p >= m_players.size()) {
                return {};
            }
            const auto &pl = m_players[p];
            QString tip = QStringLiteral("index=%1\nid=%2\nname=%3\ntype=%4\nstatus=%5\nenable=%6\nsort=%7")
                .arg(p)
                .arg(pl.id)
                .arg(pl.name)
                .arg(pl.type)
                .arg(pl.status)
                .arg(pl.enable ? QStringLiteral("true") : QStringLiteral("false"))
                .arg(pl.sort);
            if (pl.onDemand) {
                tip += QCoreApplication::translate("Nodes::DAWControllerDataModel", "\n[点播按钮]");
                for (const auto &b : pl.buttons) {
                    tip += QStringLiteral("\n  #%1 %2%3")
                        .arg(b.num)
                        .arg(b.name.isEmpty()
                            ? QCoreApplication::translate("Nodes::DAWControllerDataModel", "（未配置）")
                            : b.name)
                        .arg(b.playing ? QCoreApplication::translate("Nodes::DAWControllerDataModel", "  ▶播放中") : QString());
                }
            } else if (!pl.currentName.isEmpty()) {
                tip += QStringLiteral("\ncurrent=") + pl.currentName
                     + QStringLiteral(" [%1 / %2]").arg(fmtTime(pl.currentTime), fmtTime(pl.totalTime));
            }
            return tip;
        }

        /**
         * @brief 通道行的悬停提示（点播按钮行含绑定文件路径与 button_num）
         */
        QString channelTooltip(int channel) const
        {
            if (channel < 0 || channel >= m_channels.size()) {
                return {};
            }
            const ChannelRef &ref = m_channels[channel];
            if (ref.playerIndex < 0 || ref.playerIndex >= m_players.size()) {
                return {};
            }
            const auto &pl = m_players[ref.playerIndex];
            if (!pl.onDemand) {
                return playerTooltip(ref.playerIndex);
            }
            const int num = ref.buttonIndex + 1;
            const bool hasFile = ref.buttonIndex >= 0 && ref.buttonIndex < pl.buttons.size();
            const QString file = hasFile ? pl.buttons[ref.buttonIndex].name : QString();
            const QString path = hasFile ? pl.buttons[ref.buttonIndex].path : QString();
            QString tip = QStringLiteral("播放器: %1\n按钮: %2 (button_num=%2)\n文件: ")
                .arg(pl.name).arg(num);
            tip += (file.isEmpty()
                ? QCoreApplication::translate("Nodes::DAWControllerDataModel", "（未配置）")
                : (path.isEmpty() ? file : path));
            tip += channelPlayingOf(pl, ref.buttonIndex)
                ? QCoreApplication::translate("Nodes::DAWControllerDataModel", "\n状态: 播放中")
                : QCoreApplication::translate("Nodes::DAWControllerDataModel", "\n状态: 已停止");
            return tip;
        }

        /**
         * @brief 秒数格式化为 mm:ss（超 1 小时为 h:mm:ss）
         */
        static QString fmtTime(qint64 seconds)
        {
            if (seconds < 0) {
                seconds = 0;
            }
            const qint64 h = seconds / 3600;
            const int m = int((seconds % 3600) / 60);
            const int s = int(seconds % 60);
            if (h > 0) {
                return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
            }
            return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QLatin1Char('0'));
        }

        /**
         * @brief VariableData 转 bool（支持 bool/int/"true"/"1"）
         */
        static bool toBool(const VariableData &data)
        {
            const QVariant value = data.value();
            if (value.typeId() == QMetaType::Bool) {
                return value.toBool();
            }
            if (value.canConvert<int>()) {
                return value.toInt() != 0;
            }
            const QString text = value.toString().trimmed().toLower();
            return text == QLatin1String("true") || text == QLatin1String("1");
        }

        /**
         * @brief 判断播放状态字符串是否为播放中
         */
        static bool isPlayingStatus(const QString &status)
        {
            return status == QLatin1String("play") || status == QLatin1String("playing");
        }

        /**
         * @brief 设置状态文本
         */
        void setPollStatus(const QString &text)
        {
            if (widget && widget->statusLabel) {
                widget->statusLabel->setText(QCoreApplication::translate("Nodes::DAWControllerDataModel", "状态: %1").arg(text));
            }
        }

        static constexpr char kEpochProperty[] = "dawEpoch";
        static constexpr char kContextProperty[] = "dawContext";
        static constexpr char kDescProperty[] = "dawDesc";

        struct RowRefs
        {
            QPointer<QPushButton> toggle;   // 该通道的播放/停止按钮（每通道一行）
            QPointer<QLabel> nameLabel;
        };

        DAWControllerInterface *widget = new DAWControllerInterface();
        std::shared_ptr<VariableData> m_inData;
        std::shared_ptr<VariableData> m_outData;
        QNetworkAccessManager *m_networkManager = nullptr;
        QTimer *m_pollTimer = nullptr;

        QString m_host;
        bool m_connected = false;
        bool m_httpConnected = false;
        bool m_pendingPoll = false;
        int m_pollFailStreak = 0;
        int m_networkEpoch = 0;

        QVector<PlayerInfo> m_players;      // 按 sort 升序
        QVector<ChannelRef> m_channels;     // 端口序号 → (播放器, 按钮)
        QString m_structureKey;             // 列表结构指纹（id:type:按钮数）
        QVector<RowRefs> m_rowRefs;         // 与 m_channels 对齐的行控件引用（每通道一行）
        QVector<bool> m_desiredPlaying;     // 与 m_channels 对齐
        QVector<std::shared_ptr<VariableData>> m_statusOutputs; // 与 Out 端口对齐
        QVector<bool> m_lastOutputValues;
    };

}
