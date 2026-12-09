#pragma once

#include <QtCore/QObject>
#include <QtWidgets/QLabel>
#include <QTimer>
#include <QDebug>
#include <QSignalBlocker>

#include <QtNodes/NodeDelegateModel>
#include <QtNodes/NodeDelegateModelRegistry>
#include "NodeDataList.hpp"
#include "TimestampGenerator/TimestampGenerator.hpp"
#include <QtCore/qglobal.h>
#include "ArtnetTimeCodeDecoderInterface.h"
#include <QJsonObject>
#include "PluginDefinition.hpp"
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/Devices/ArtnetSender/ArtnetService.h"
#include "StatusContainer/GlobalEventBus.hpp"

using QtNodes::NodeData;
using QtNodes::NodeDataType;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;

struct GlobalEvent;

namespace Nodes {
    /**
     * @brief Art-Net 时间码解码节点模型
     * - 从 ArtnetService 接收 ArtTimeCode（OpTimeCode 0x9700），解析为时间码
     * - Out 0~4：FRAMES/SECONDS/MINUTES/HOURS/TOTAL（VariableData）
     * - Out 5：SYNC 时钟源（TC 含用户偏移映射为内部秒，可驱动 AudioDecoder 等从机节点）
     * - >500ms 无新帧 → SYNC 置无效（跟随端保持定格，TC 恢复自动重新锁定）
     * - 时间码与 universe 无关（全网广播语义），无需输入过滤
     */
    class ArtnetTimeCodeDecoderDataModel : public AbstractDelegateModel
    {
        Q_OBJECT
        Q_PROPERTY(int offset READ offset WRITE setOffset NOTIFY offsetChanged)

    public:
        ArtnetTimeCodeDecoderDataModel()
            : _label(new ArtnetTimeCodeDecoderInterface())
        {
            InPortCount = 0;
            OutPortCount = 6;
            CaptionVisible = true;
            Resizable = false;
            PortEditable = false;
            WidgetEmbeddable = false;
            Caption = PLUGIN_NAME;

            // 同步源状态：对外以 SyncData（内部秒）发布，图内同步统一走全局时钟
            m_syncState = std::make_shared<SyncSharedState>(QStringLiteral("ArtnetTimeCodeDecoder"));

            // TC 失联看门狗：>500ms 无新帧则置无效（跟随端据此联动停止）
            m_tcWatchdog = new QTimer(this);
            m_tcWatchdog->setInterval(200);
            connect(m_tcWatchdog, &QTimer::timeout, this, [this]() {
                if (m_lastFrameTickMs > 0
                    && QDateTime::currentMSecsSinceEpoch() - m_lastFrameTickMs > 500) {
                    m_syncState->setActive(false);
                }
            });
            m_tcWatchdog->start();

            // ArtTimeCode 接收：ArtnetService 单例在自身工作线程解析并经队列信号投递到主线程
            // （TimeCodeFrame 元类型已在 ArtnetService 构造时注册，queued 投递可用）
            connect(ArtnetService::getInstance(), &ArtnetService::receiveTimeCode,
                    this, &ArtnetTimeCodeDecoderDataModel::onReceivedTimecodeFrame);

            registerBindings();
        }

        ~ArtnetTimeCodeDecoderDataModel() override
        {
            GlobalEventBus::instance()->unsubscribe(this);
        }

        int offset() const { return _offset; }

        void setOffset(int value)
        {
            if (_offset == value) {
                return;
            }
            _offset = value;
            {
                QSignalBlocker blocker(_label->timeCodeOffsetSpinBox);
                _label->timeCodeOffsetSpinBox->setValue(_offset);
            }
            emit offsetChanged(_offset);
        }

        NodeDataType dataType(PortType const portType, PortIndex const portIndex) const override
        {
            Q_UNUSED(portType);
            return (portIndex == 5) ? SyncData().type() : VariableData().type();
        }

        QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override
        {
            if (portType != PortType::Out) {
                return {};
            }
            switch (portIndex) {
                case 0: return QStringLiteral("FRAMES");
                case 1: return QStringLiteral("SECONDS");
                case 2: return QStringLiteral("MINUTES");
                case 3: return QStringLiteral("HOURS");
                case 4: return QStringLiteral("TOTAL");
                case 5: return QStringLiteral("SYNC");
                default: return {};
            }
        }

        std::shared_ptr<NodeData> outData(PortIndex const port) override
        {
            switch (port) {
                case 5:
                    // SYNC 时钟源输出口：TC 已映射为内部秒（含用户偏移）
                    return std::make_shared<SyncData>(m_syncState);
                case 0:
                    return std::make_shared<VariableData>(_timeCodeFrame.frames);
                case 1:
                    return std::make_shared<VariableData>(_timeCodeFrame.seconds);
                case 2:
                    return std::make_shared<VariableData>(_timeCodeFrame.minutes);
                case 3:
                    return std::make_shared<VariableData>(_timeCodeFrame.hours);
                case 4:
                    return std::make_shared<VariableData>(timecode_frame_to_frames(_timeCodeFrame, _timeCodeFrame.type));
                default:
                    return std::make_shared<VariableData>();
            }
        }

        QWidget *embeddedWidget() override { return _label; }

        /** @brief 无输入端口（时间码来自网络），空实现满足纯虚接口 */
        void setInData(std::shared_ptr<NodeData>, PortIndex const) override {}

        QJsonObject save() const override
        {
            QJsonObject modelJson = NodeDelegateModel::save();
            modelJson["offset"] = _offset;
            return modelJson;
        }

        void load(QJsonObject const &jsonObj) override
        {
            if (jsonObj.contains("offset")) {
                setOffset(jsonObj["offset"].toInt());
            }
        }

    signals:
        void offsetChanged(int offset);

    public slots:
        /**
         * @brief 收到 ArtTimeCode 帧的槽函数（经队列信号从工作线程投递到主线程）
         * @param frame 解析得到的时间码帧
         * @param senderHost 发送方 IP（仅用于状态显示）
         */
        void onReceivedTimecodeFrame(TimeCodeFrame frame, QString senderHost)
        {
            _label->setTimeStamp(frame);
            _timeCodeFrame = timecode_frame_add(frame, _offset);
            // 状态拆两行：状态/帧率一行、来源 IP 一行——单行长文本会把节点撑宽
            _label->setStatus(false, QStringLiteral("Decoding · %1fps\nSrc: %2")
                .arg(timecode_frames_per_sec(_timeCodeFrame.type))
                .arg(senderHost));

            // ---- 时钟源发布：TC（含用户偏移）→ 内部秒 → 共享同步状态 ----
            {
                const int fps = timecode_frames_per_sec(_timeCodeFrame.type);
                const double sec = _timeCodeFrame.hours * 3600.0
                    + _timeCodeFrame.minutes * 60.0
                    + _timeCodeFrame.seconds
                    + double(_timeCodeFrame.frames) / double(fps > 0 ? fps : 25);
                m_syncState->setActive(true);
                m_syncState->write(sec,
                                   TimestampGenerator::getInstance()->getCurrentFrameCount(),
                                   true);
                m_lastFrameTickMs = QDateTime::currentMSecsSinceEpoch();
            }

            // 通知输出端口数据更新
            emit dataUpdated(0);
            emit dataUpdated(1);
            emit dataUpdated(2);
            emit dataUpdated(3);
            emit dataUpdated(4);
            emit dataUpdated(5);
        }

        void onGlobalEvent(const GlobalEvent &ev)
        {
            if (ev.kind != GlobalEventKind::Command) {
                return;
            }

            const QString localPath = ev.address.mid(ev.address.lastIndexOf(QLatin1Char('/')) + 1);
            if (localPath == QLatin1String("offset")) {
                setOffset(ev.payload.toInt());
            }
        }

    protected:
        void afterModelReady() override
        {
            AbstractDelegateModel::afterModelReady();
            auto *bus = GlobalEventBus::instance();
            bus->subscribe(makeFullOscAddress(QStringLiteral("/offset")), this, SLOT(onGlobalEvent(GlobalEvent)));
        }

    private:
        void registerBindings()
        {
            {
                NodeDelegateModel::ExternalBinding b;
                b.member = "offset";
                b.control = _label->timeCodeOffsetSpinBox;
                AbstractDelegateModel::registerExternalBinding(QStringLiteral("/offset"), this, b);
            }
        }

        ArtnetTimeCodeDecoderInterface *_label = nullptr;                    ///< 时间码显示界面
        TimeCodeFrame _timeCodeFrame;                                   ///< 当前时间码帧（含偏移）

        // ---- SyncData 时钟源发布 ----
        std::shared_ptr<SyncSharedState> m_syncState;                   ///< 对外发布的同步状态（TC→内部秒）
        QTimer *m_tcWatchdog = nullptr;                                 ///< TC 失联看门狗
        qint64 m_lastFrameTickMs = 0;                                   ///< 最后收到 TC 帧的时刻（ms）

        int _offset = 0;
    };
}
