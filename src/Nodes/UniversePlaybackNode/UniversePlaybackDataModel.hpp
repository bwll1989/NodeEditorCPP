#pragma once

#include "NodeDataList.hpp"
#include <QtNodes/NodeDelegateModel>
#include <QtCore/QObject>
#include <iostream>
#include <QPushButton>
#include <QtCore/qglobal.h>
#include "UniversePlaybackInterface.hpp"
#include <QVariantMap>
#include <QByteArray>
#include <QJsonArray>
#include <QTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QFileDialog>
#include <QDateTime>
#include <QDebug>
#include <QSignalBlocker>
#include "Common/AppConfig/ConfigManager.h"
#include "Common/BaseClass/AbstractDelegateModel.h"
#include "Common/Devices/StatusContainer/GlobalEventBus.hpp"
#include "Common/DataTypes/SyncData.h"
#include "Common/DataTypes/Sync/SyncFollowerAdapter.h"
#include "Common/Devices/TimestampGenerator/TimestampGenerator.hpp"

// FFmpeg头文件
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
}

using QtNodes::ConnectionPolicy;
using QtNodes::NodeData;
using QtNodes::NodeDelegateModel;
using QtNodes::PortIndex;
using QtNodes::PortType;
using namespace NodeDataTypes;

namespace Nodes
{
/**
 * @brief Artnet Universe回放节点 - 从HAP视频文件回放DMX数据
 * 支持HAP 25fps格式视频，水平128像素RGBA代表512个DMX通道，竖直每4行代表一个Universe
 * 支持动态Universe数量，根据视频高度自动计算
 */
class UniversePlaybackDataModel : public AbstractDelegateModel
{
    Q_OBJECT
    Q_PROPERTY(int universe READ getUniverse WRITE setUniverse NOTIFY universeChanged)
    Q_PROPERTY(int subnet READ getSubnet WRITE setSubnet NOTIFY subnetChanged)
    Q_PROPERTY(int net READ getNet WRITE setNet NOTIFY netChanged)
    Q_PROPERTY(bool isLooping READ getIsLooping WRITE setIsLooping NOTIFY isLoopingChanged)
    Q_PROPERTY(bool isPlaying READ getIsPlaying WRITE setIsPlaying NOTIFY isPlayingChanged)
    Q_PROPERTY(QString fileName READ getFileName WRITE setFileName NOTIFY fileNameChanged)
    Q_PROPERTY(double position READ getPosition WRITE setPosition NOTIFY positionChanged)

public:
    /**
     * @brief 构造函数，初始化Artnet Universe回放节点
     */
    UniversePlaybackDataModel();

    ~UniversePlaybackDataModel() override {
        // 【v2】从机退订先于成员析构（通道连接先于 follower 释放）；重试拍先停
        if (m_syncRetryTimer) {
            m_syncRetryTimer->stop();
        }
        if (m_follower) {
            m_follower->detach();
        }
        if (playbackTimer) {
            playbackTimer->stop();
            // 断开定时器与本对象的连接，避免销毁后仍触发槽函数
            playbackTimer->disconnect(this);
        }
        if (widget) {
            // 断开界面与本对象的所有连接，避免本对象销毁后收到界面回调
            widget->disconnect(this);
        }

        // 无论播放状态如何，都设置为不播放并清理资源
        m_isPlaying = false;
        cleanupFFmpeg();
    }

    /**
     * @brief 获取端口标题
     */
    QString portCaption(QtNodes::PortType portType, QtNodes::PortIndex portIndex) const override;

    /**
     * @brief 获取端口数据类型
     */
    NodeDataType dataType(PortType portType, PortIndex portIndex) const override;

    /**
     * @brief 获取输出数据
     */
    std::shared_ptr<NodeData> outData(PortIndex const port) override;

    /**
     * @brief 处理输入数据（此节点无输入）
     */
    void setInData(std::shared_ptr<NodeData> data, PortIndex const portIndex) override;

    /**
     * @brief 保存节点状态
     */
    QJsonObject save() const override;

    /**
     * @brief 加载节点状态
     */
    void load(const QJsonObject &p) override;

    /**
     * @brief 获取嵌入式控件
     */
    QWidget *embeddedWidget() override {
        return widget;
    }

    void afterModelReady() override;

    // Property Getters and Setters
    int getUniverse() const { return m_universe; }
    void setUniverse(int universe);

    int getSubnet() const { return m_subnet; }
    void setSubnet(int subnet);

    int getNet() const { return m_net; }
    void setNet(int net);

    bool getIsLooping() const { return m_isLooping; }
    void setIsLooping(bool looping);

    bool getIsPlaying() const { return m_isPlaying; }
    void setIsPlaying(bool playing);

    QString getFileName() const { return m_fileName; }
    void setFileName(const QString& fileName);

    /** @brief 当前回放位置（秒），OSC /position 与外部控制读取 */
    double getPosition() const { return m_currentTimestampMs / 1000.0; }
    /** @brief 定位到指定秒（OSC /position 远程 seek 入口） */
    void setPosition(double sec);

signals:
    void errorOccurred(const QString& error);
    void universeChanged(int universe);
    void subnetChanged(int subnet);
    void netChanged(int net);
    void isLoopingChanged(bool looping);
    void isPlayingChanged(bool playing);
    void fileNameChanged(QString fileName);
    void positionChanged(double position);

public slots:
    void onGlobalEvent(const GlobalEvent& ev);

private slots:
    void onClearDataClicked();
    void onPlaybackTimer();
    /**
     * @brief 【v2 resolve 落空重试拍】源 v1 快照首写前 SyncAutoBridge 未建通道，
     * 连线拍 resolve 落空——40ms 重试直到源首写建通道（成功即停）；拔线
     * （m_syncSource 清空）即停。attach 幂等（内部先 detach），重复进入安全。
     */
    void retrySyncAttach();

private:
    // ---- 【v2 Clocked 从机】四命令动作（经 SyncFollowerAdapter 装配，决策在基类）----
    /**
     * Play：EOF 待命守卫（恢复点超媒体时长-50ms 拒收→基类重试状态机，
     * 等源回拉 Locate；防「起播→EOF 停止→又起播」闪烁循环）→
     * committed==恢复点零定位续播 → 否则 seekToSec 定位后起播（忠实非回跳）。
     */
    NodeDataTypes::syncv2::expected<void, NodeDataTypes::syncv2::Refusal>
    applySyncPlay(const NodeDataTypes::syncv2::SyncCommand& cmd);
    /// Stop：原地定格零 seek（m_syncSource 句柄尚在→非从机回卷不触发，
    /// 播放头不动=构造性零跳变）+ 冻结位与权威位差 >1 帧防御对齐。
    void applySyncStop(const NodeDataTypes::syncv2::SyncCommand& cmd);
    /// Locate：seekToSec 忠实跳（唯一无 Play 的位置突变来源）。
    void applySyncLocate(const NodeDataTypes::syncv2::SyncCommand& cmd);
    /// 纠偏动作（决策在基类伺服律）：Slew 降级（引擎无变速原语）；
    /// Step（≤2 帧小跳，FFV1 全 intra seek 廉价）与 Seek（>2 帧，基类限频
    /// ≥200ms）均 seekToSec——落后/超前均纠（v1 双向纠偏语义保留）；
    /// 定格/待命态不纠偏。
    void applySyncCorrection(double errSec, NodeDataTypes::syncv2::SyncFollowerBase::Correct how);
    /// 【v2 本地接管语义】（12-08 象限，对齐 Audio/Video Decoder）：
    /// 本地起播=脱离跟随（源 Play 沿经白名单自动重跟）；本地停/暂停=
    /// 源播放中脱离、源暂停中回归。命令路径经 m_syncCmdGuard 抑制。
    void syncTakeoverOnLocalTransport(bool playing);
    void initializeFFmpeg();
    void cleanupFFmpegInternal();
    void cleanupFFmpeg();
    void adjustUniverseCount(int videoHeight);
    bool openVideo(const QString& filename);
    void startPlayback();
    void stopPlayback();
    /** @brief 定位到指定秒：seek 视频流 + flush 解码器 + 更新时间显示 */
    void seekToSec(double sec);
    /** @brief 主机发布——把当前回放位置写入共享同步状态（需已持有 m_mutex） */
    void publishSyncState();
    bool readNextFrame();
    void extractAndUpdateDmxData();
    void updateAllUniverseData();
    void updateUniverseData(int universeIndex);
    void updateAllUniverseDataInternal();

private:
    // FFmpeg相关成员变量
    AVFormatContext* m_formatContext = nullptr;
    AVCodecContext* m_codecContext = nullptr;
    const AVCodec* m_codec = nullptr;
    AVFrame* m_frame = nullptr;
    AVPacket* m_packet = nullptr;
    int m_videoStreamIndex = -1;
    int m_videoWidth = 0;
    int m_videoHeight = 0;
    double m_timeBase = 0.0;
    double m_fps = 25.0;
    double m_duration = 0.0;
    mutable QRecursiveMutex m_mutex;
    
    // Internal state
    int m_universe = 0;
    int m_subnet = 0;
    int m_net = 0;
    QString m_fileName;
    bool m_isLooping = false;
    bool m_isPlaying = false;

    // 播放控制
    QTimer* playbackTimer = nullptr;

    // ---- 节点间同步（SyncData 体系）----
    std::shared_ptr<SyncSharedState> m_syncPublisher;  ///< 主机：发布本节点回放位置（v1 write 链路零改动，SyncAutoBridge 自动转写 v2）
    std::shared_ptr<SyncSharedState> m_syncSource;     ///< 从机：源 v1 句柄（v2 通道 resolve 键 + 落空重试基准）
    std::unique_ptr<NodeDataTypes::syncv2::SyncFollowerAdapter> m_follower; ///< 【v2 Clocked 伺服从机】订阅/去重/失联守卫/伺服决策全在基类
    QTimer* m_syncRetryTimer = nullptr;                ///< resolve 落空重试拍（源首写建通道后收敛即停）
    bool m_syncCmdGuard = false;                       ///< 同步命令路径守卫（防 Play/Stop 命令经 setIsPlaying 自挂起）
    
    // 动态Universe支持
    int currentUniverseCount = 0;  // 当前Universe数量

    // 数据存储（动态大小）
    QList<QByteArray> dmxDataList;                    // 动态数量的Universe的512通道DMX数据
    QList<std::shared_ptr<VariableData>> universeOutputs; // 动态数量的Universe输出数据
    
    qint64 m_currentTimestampMs {0};

    Nodes::UniversePlaybackInterface * widget = new Nodes::UniversePlaybackInterface();
};
}
