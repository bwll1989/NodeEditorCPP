//
// Created by WuBin on 2026/2/6.
//

#pragma once

#include <QObject>
#include <QString>
#include <QJsonObject>
#include "ConstantDefines.h"
#ifdef APPCONFIG_LIBRARY
#define APPCONFIG_EXPORT Q_DECL_EXPORT
#else
#define APPCONFIG_EXPORT Q_DECL_IMPORT
#endif

class APPCONFIG_EXPORT ConfigManager : public QObject
{
    Q_OBJECT

public:
    static ConfigManager& instance();

    // Getters
    int getMaxRecentFiles() const;
    int getHttpServerPort() const;
    QString getExtraFeedbackHost() const;
    int getExtraFeedbackPort() const;
    int getExtraControlPort() const;
    QString getOscInternalControlHost() const;
    bool isDefaultDarkTheme() const;
    int getMaxLogEntries() const;
    int getMaxLogSaveEntries() const;
    QStringList getRecentFiles() const;
    QString getCurrentFlowPath() const;
    bool isOscEnabled() const;
    bool isMqttEnabled() const;
    QString getMqttHost() const;
    int getMqttPort() const;
    QString getMqttUsername() const;
    QString getMqttPassword() const;
    QString getMqttControlTopic() const;
    QString getMqttFeedbackTopic() const;
    QString getWebAccessPassword() const;
    bool isAutosaveEnabled() const;
    int getAutosaveIntervalSeconds() const;
    double getTimestampFrameRate() const;
    int getAudioOutputDelayFrames() const;
    QString getLicenseCode() const;
    /// 激活码（生成 .ft 激活请求用，填写一次后持久化显示）
    QString getActivationCode() const;
    /**
     * @brief 获取 Art-Net 多源合并策略（0=HTP 取大，1=LTP 后写优先）
     * @return int ArtnetMergeMode 枚举值
     */
    int getArtnetMergeMode() const;
    /**
     * @brief 获取 Art-Net 发送节拍频率（Hz，每周期重发所有活跃端点的当前状态）
     * @return int 频率值，钳制范围 1-100
     */
    int getArtnetSendFps() const;
    /**
     * @brief 获取场景自动下发节流间隔（ms）——sceneEdited 后每隔该间隔
     *        广播一拍最新场景到显示端（编辑中持续跟手）。钳制范围 20-2000
     */
    int getSceneAutoPublishMs() const;
    /**
     * @brief 获取 headless（Merge-Link Runtime）时间轴自动回放循环开关
     * @return bool true = 播到时间轴末尾回零续播；false = 播完停止
     * @note 仅 headless 运行时消费（Settings.ini Runtime/HeadlessTimelineLoop，
     *       默认开）；GUI 循环态由播放控制器会话内维护，不读此项
     */
    bool isHeadlessTimelineLoop() const;
    /**
     * @brief 获取界面语言（"zh" = 中文默认，"en" = 英文，经翻译文件 flow_en.qm）
     * @note 语言切换需重启生效：UI 文本在构造期写入，无 retranslate 链路
     */
    QString getLanguage() const;
    /**
     * @brief 设置界面语言并立即持久化（General/Language）
     * @param lang 语言键（zh/en/ja/zh_TW/fr，未知值回退 "zh"）
     */
    void setLanguage(const QString& lang);
    /**
     * @brief 获取导入视频默认处理方式（General/ImportTranscodeMode）
     * @return "ask"=每次询问（默认，UI 弹窗）/ "hap5"=转码为 HAP5 / "original"=保持原格式
     */
    QString getImportTranscodeMode() const;
    /**
     * @brief 设置导入视频默认处理方式并立即持久化（General/ImportTranscodeMode）
     * @param mode "ask"/"hap5"/"original"，未知值回退 "ask"
     */
    void setImportTranscodeMode(const QString& mode);
    /**
     * @brief 获取预览回放帧率上限（General/PreviewFpsCap，fps）
     * @return 15 = 默认档（编辑预览 15fps，牺牲流畅度换解码/合成/上传
     *         全链路线性降载）；0 = 不限（30~60fps 原始手感）；钳制 0-60
     * @note 仅 editor 预览画布消费（PreviewRenderer 泵节流闸门）；display
     *       端输出质量不受影响。类似代理模式思路：降回放质量换性能
     */
    int getPreviewFpsCap() const;
    /**
     * 函数级注释：将新路径加入最近文件列表
     * - 规则：去重后插入到首位；保留最多 MaxRecentFiles 个
     * - 同步写入配置文件
     */
    void addRecentFile(const QString& path);
    /**
     * 更新配置并保存
     * @param newConfig 包含新配置值的 JSON 对象
     */
    void updateConfig(const QJsonObject& newConfig);

    // Public for reset functionality
    void loadConfig();
    void createDefaultConfig();

private:
    ConfigManager();
    ~ConfigManager() override = default;
    ConfigManager(const ConfigManager&) = delete;
    ConfigManager& operator=(const ConfigManager&) = delete;

    void saveConfig();

    QString m_configPath;

    // Config values
    int m_maxRecentFiles;
    int m_httpServerPort;
    QString m_extraFeedbackHost;
    int m_extraFeedbackPort;
    int m_extraControlPort;
    QString m_oscInternalControlHost;
    bool m_oscEnabled;
    bool m_mqttEnabled;
    QString m_mqttHost;
    int m_mqttPort;
    QString m_mqttUsername;
    QString m_mqttPassword;
    QString m_mqttControlTopic;
    QString m_mqttFeedbackTopic;
    QString m_webAccessPassword;
    bool m_defaultDarkTheme;
    int m_MaxLogEntries;
    int m_MaxLogSaveEntries;
    bool m_autosaveEnabled;
    int m_autosaveIntervalSeconds;
    double m_timestampFrameRate;
    int m_audioOutputDelayFrames;
    QString m_licenseCode;
    QString m_activationCode; ///< 激活码（设置页填写后持久化）
    int m_artnetMergeMode; ///< Art-Net 多源合并策略（ArtnetMergeMode 枚举值）
    int m_artnetSendFps;   ///< Art-Net 发送节拍频率（Hz）
    int m_sceneAutoPublishMs; ///< 场景自动下发节流间隔（ms，Network/SceneAutoPublishMs）
    bool m_headlessTimelineLoop; ///< headless 时间轴回放循环（Runtime/HeadlessTimelineLoop）
    QString m_language; ///< 界面语言（General/Language，zh/en/ja/zh_TW/fr，切换需重启）
    QString m_importTranscodeMode; ///< 导入视频默认处理（General/ImportTranscodeMode，ask/hap5/original）
    int m_previewFpsCap; ///< 预览回放帧率上限 fps（General/PreviewFpsCap，0=不限，默认 15）
    QStringList m_recentFiles;
    QString m_currentFlowPath;
};

