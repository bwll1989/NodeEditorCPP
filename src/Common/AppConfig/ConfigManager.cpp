//
// Created by WuBin on 2026/2/6.
//

#include "ConfigManager.h"
#include <QJsonObject>
#include <QStringList>
#include <QFile>
#include <QDir>
#include <QDebug>
#include <QSettings>

namespace {

QString sanitizeMqttHost(QString host)
{
    host = host.trimmed();
    static const QStringList prefixes = {
        QStringLiteral("mqtts://"),
        QStringLiteral("mqtt://"),
        QStringLiteral("ssl://"),
        QStringLiteral("tcp://"),
        QStringLiteral("ws://"),
        QStringLiteral("wss://"),
    };
    for (const QString& prefix : prefixes) {
        if (host.startsWith(prefix, Qt::CaseInsensitive)) {
            host = host.mid(prefix.size());
            break;
        }
    }
    const int slash = host.indexOf(QLatin1Char('/'));
    if (slash > 0) {
        host = host.left(slash);
    }
    const int colon = host.lastIndexOf(QLatin1Char(':'));
    if (colon > 0) {
        bool ok = false;
        host.mid(colon + 1).toUShort(&ok);
        if (ok) {
            host = host.left(colon);
        }
    }
    return host.trimmed();
}

} // namespace

ConfigManager& ConfigManager::instance()
{
    static ConfigManager instance;
    return instance;
}

ConfigManager::ConfigManager()
    : m_maxRecentFiles(AppConfigs::MAX_RECENT_FILES)
    , m_httpServerPort(AppConfigs::HTTP_SERVER_PORT)
    , m_extraFeedbackHost(AppConfigs::EXTRA_FEEDBACK_HOST)
    , m_extraFeedbackPort(AppConfigs::EXTRA_FEEDBACK_PORT)
    , m_extraControlPort(AppConfigs::EXTRA_CONTROL_PORT)
    , m_oscInternalControlHost(AppConfigs::OSC_INTERNAL_CONTROL_HOST)
    , m_oscEnabled(AppConfigs::OSC_ENABLED)
    , m_mqttEnabled(AppConfigs::MQTT_ENABLED)
    , m_restApiEnabled(false) // REST v1 管理面默认关（安全默认：Settings 按需开放）
    , m_mqttHost(AppConfigs::MQTT_HOST)
    , m_mqttPort(AppConfigs::MQTT_PORT)
    , m_mqttControlTopic(AppConfigs::MQTT_CONTROL_TOPIC)
    , m_mqttFeedbackTopic(AppConfigs::MQTT_FEEDBACK_TOPIC)
    , m_webAccessPassword(AppConfigs::WEB_ACCESS_PASSWORD)
    , m_defaultDarkTheme(AppConfigs::DEFAULT_DARK_THEME)
    , m_MaxLogEntries(AppConfigs::MAX_LOG_ENTRIES)
    , m_MaxLogSaveEntries(AppConfigs::MAX_LOG_SAVE_ENTRIES)
    , m_autosaveEnabled(AppConfigs::AUTOSAVE_ENABLED)
    , m_autosaveIntervalSeconds(AppConfigs::AUTOSAVE_INTERVAL_SECONDS)
    , m_recoveryPromptEnabled(AppConfigs::RECOVERY_PROMPT_ENABLED)
    , m_timestampFrameRate(AppConfigs::TIMESTAMP_FRAME_RATE)
    , m_audioOutputDelayFrames(AppConfigs::AUDIO_OUTPUT_DELAY_FRAMES)
    , m_artnetMergeMode(AppConfigs::ARTNET_MERGE_MODE)
    , m_artnetSendFps(AppConfigs::ARTNET_SEND_FPS)
    , m_sceneAutoPublishMs(AppConfigs::SCENE_AUTO_PUBLISH_MS)
    , m_headlessTimelineLoop(true)
    , m_language(QStringLiteral("zh"))
    , m_importTranscodeMode(QStringLiteral("ask"))
    , m_previewFpsCap(15)
{
    QString configDir = AppConstants::RECENT_FILES_STORAGE_DIR;
    QDir().mkpath(configDir);
    m_configPath = configDir + "/Settings.ini";
    
    loadConfig();
}

int ConfigManager::getMaxRecentFiles() const { return m_maxRecentFiles; }
int ConfigManager::getHttpServerPort() const { return m_httpServerPort; }
QString ConfigManager::getExtraFeedbackHost() const { return m_extraFeedbackHost; }
int ConfigManager::getExtraFeedbackPort() const { return m_extraFeedbackPort; }
int ConfigManager::getExtraControlPort() const { return m_extraControlPort; }
QString ConfigManager::getOscInternalControlHost() const { return m_oscInternalControlHost; }
bool ConfigManager::isDefaultDarkTheme() const { return m_defaultDarkTheme; }
int ConfigManager::getMaxLogEntries() const { return m_MaxLogEntries; }
int ConfigManager::getMaxLogSaveEntries() const { return m_MaxLogSaveEntries; }
QStringList ConfigManager::getRecentFiles() const { return m_recentFiles; }
QString ConfigManager::getCurrentFlowPath() const { return m_currentFlowPath; }
bool ConfigManager::isOscEnabled() const { return m_oscEnabled; }
bool ConfigManager::isMqttEnabled() const { return m_mqttEnabled; }
bool ConfigManager::isRestApiEnabled() const { return m_restApiEnabled; }
QString ConfigManager::getMqttHost() const { return m_mqttHost; }
int ConfigManager::getMqttPort() const { return m_mqttPort; }
QString ConfigManager::getMqttUsername() const { return m_mqttUsername; }
QString ConfigManager::getMqttPassword() const { return m_mqttPassword; }
QString ConfigManager::getMqttControlTopic() const { return m_mqttControlTopic; }
QString ConfigManager::getMqttFeedbackTopic() const { return m_mqttFeedbackTopic; }
QString ConfigManager::getWebAccessPassword() const { return m_webAccessPassword; }
bool ConfigManager::isAutosaveEnabled() const { return m_autosaveEnabled; }
int ConfigManager::getAutosaveIntervalSeconds() const { return m_autosaveIntervalSeconds; }
bool ConfigManager::isRecoveryPromptEnabled() const { return m_recoveryPromptEnabled; }
double ConfigManager::getTimestampFrameRate() const { return AppConfigs::TIMESTAMP_FRAME_RATE; }
int ConfigManager::getAudioOutputDelayFrames() const { return m_audioOutputDelayFrames; }
int ConfigManager::getSceneAutoPublishMs() const { return m_sceneAutoPublishMs; }
bool ConfigManager::isHeadlessTimelineLoop() const { return m_headlessTimelineLoop; }
QString ConfigManager::getLanguage() const { return m_language; }
void ConfigManager::setLanguage(const QString& lang)
{
    // 仅接受已知语言代码，未知值回退中文（源文语言，无翻译文件即原生显示）
    static const QStringList kKnownLanguages = {
        QStringLiteral("zh"), QStringLiteral("en"), QStringLiteral("ja"),
        QStringLiteral("zh_TW"), QStringLiteral("fr"),
    };
    m_language = kKnownLanguages.contains(lang) ? lang : QStringLiteral("zh");
    saveConfig();
}

QString ConfigManager::getImportTranscodeMode() const { return m_importTranscodeMode; }

int ConfigManager::getPreviewFpsCap() const { return m_previewFpsCap; }

void ConfigManager::setImportTranscodeMode(const QString& mode)
{
    // 仅接受已知键，未知值回退 ask（每次询问，导入含视频时由 UI 弹窗决策）
    static const QStringList kKnownModes = {
        QStringLiteral("ask"), QStringLiteral("hap5"), QStringLiteral("original"),
        QStringLiteral("fap"),
    };
    m_importTranscodeMode = kKnownModes.contains(mode) ? mode : QStringLiteral("ask");
    saveConfig();
}
QString ConfigManager::getLicenseCode() const { return m_licenseCode; }
int ConfigManager::getArtnetMergeMode() const { return m_artnetMergeMode; }
int ConfigManager::getArtnetSendFps() const { return m_artnetSendFps; }

void ConfigManager::addRecentFile(const QString& path)
{
    if (path.isEmpty())
        return;

    QString abs = path;
    abs = abs.replace("\\", "/"); // 统一分隔符
    m_recentFiles.removeAll(abs);
    m_recentFiles.prepend(abs);
    while (m_recentFiles.size() > m_maxRecentFiles) {
        m_recentFiles.removeLast();
    }
    saveConfig();
    m_currentFlowPath = abs;
}


void ConfigManager::loadConfig()
{
    QSettings settings(m_configPath, QSettings::IniFormat);

    // General
    m_maxRecentFiles = settings.value("General/MaxRecentFiles", AppConfigs::MAX_RECENT_FILES).toInt();
    m_defaultDarkTheme = settings.value("General/DefaultDarkTheme", AppConfigs::DEFAULT_DARK_THEME).toBool();
    m_recentFiles = settings.value("General/RecentFiles").toStringList();

    // Network
    m_httpServerPort = settings.value("Network/HttpServerPort", AppConfigs::HTTP_SERVER_PORT).toInt();
    m_extraFeedbackHost = settings.value("Network/ExtraFeedbackHost", AppConfigs::EXTRA_FEEDBACK_HOST).toString();
    m_extraFeedbackPort = settings.value("Network/ExtraFeedbackPort", AppConfigs::EXTRA_FEEDBACK_PORT).toInt();
    m_extraControlPort = settings.value("Network/ExtraControlPort", AppConfigs::EXTRA_CONTROL_PORT).toInt();
    m_oscInternalControlHost = settings.value("Network/OscInternalControlHost", AppConfigs::OSC_INTERNAL_CONTROL_HOST).toString();
    m_oscEnabled = settings.value("Network/OscEnabled", AppConfigs::OSC_ENABLED).toBool();
    m_mqttEnabled = settings.value("Network/MqttEnabled", AppConfigs::MQTT_ENABLED).toBool();
    // REST v1 管理面开关（/api/v1/graph|tasks，MCP/外部工具）：默认关——
    // 攻击面按需开放；Runtime 恒禁用（不装配），GUI Settings 可即时切换
    m_restApiEnabled = settings.value("Network/RestApiEnabled", false).toBool();
    m_mqttHost = sanitizeMqttHost(settings.value("Network/MqttHost", AppConfigs::MQTT_HOST).toString());
    m_mqttPort = settings.value("Network/MqttPort", AppConfigs::MQTT_PORT).toInt();
    m_mqttUsername = settings.value("Network/MqttUsername").toString();
    m_mqttPassword = settings.value("Network/MqttPassword").toString();
    m_mqttControlTopic = settings.value("Network/MqttControlTopic", AppConfigs::MQTT_CONTROL_TOPIC).toString();
    m_mqttFeedbackTopic = settings.value("Network/MqttFeedbackTopic", AppConfigs::MQTT_FEEDBACK_TOPIC).toString();
    m_webAccessPassword = settings.value("Network/WebAccessPassword", AppConfigs::WEB_ACCESS_PASSWORD).toString();
    // Log
    m_MaxLogEntries = qBound(1, settings.value("Log/MaxLogEntries", AppConfigs::MAX_LOG_ENTRIES).toInt(), 10000);
    m_MaxLogSaveEntries = qBound(1, settings.value("Log/MaxLogSaveEntries", AppConfigs::MAX_LOG_SAVE_ENTRIES).toInt(), 3650);
    // Autosave
    m_autosaveEnabled = settings.value("Autosave/Enabled", AppConfigs::AUTOSAVE_ENABLED).toBool();
    m_autosaveIntervalSeconds = settings.value("Autosave/IntervalSeconds",
                                                AppConfigs::AUTOSAVE_INTERVAL_SECONDS).toInt();
    m_autosaveIntervalSeconds = qBound(5, m_autosaveIntervalSeconds, 3600);
    m_recoveryPromptEnabled = settings.value("Autosave/RecoveryPrompt",
                                             AppConfigs::RECOVERY_PROMPT_ENABLED).toBool();
    // 时钟帧率固定为常量，忽略已保存的旧值
    m_timestampFrameRate = AppConfigs::TIMESTAMP_FRAME_RATE;
    m_audioOutputDelayFrames = settings.value("Timestamp/AudioOutputDelayFrames",
                                              AppConfigs::AUDIO_OUTPUT_DELAY_FRAMES).toInt();
    m_audioOutputDelayFrames = qBound(0, m_audioOutputDelayFrames, 16);
    m_licenseCode = settings.value("License/Code").toString();
    // 激活码流程已废除（2026-12-16 改为浏览器扫码激活）：清理历史配置残留键
    if (settings.contains(QStringLiteral("License/ActivationCode"))) {
        settings.remove(QStringLiteral("License/ActivationCode"));
    }
    // Art-Net 多源合并策略：0=HTP(取大) 1=LTP(后写优先)，越界回退默认值
    m_artnetMergeMode = qBound(0, settings.value("Network/ArtnetMergeMode", AppConfigs::ARTNET_MERGE_MODE).toInt(), 1);
    // Art-Net 发送节拍频率（Hz），钳制 1-100
    m_artnetSendFps = qBound(1, settings.value("Network/ArtnetSendFps", AppConfigs::ARTNET_SEND_FPS).toInt(), 100);
    // 场景自动下发节流间隔（ms），钳制 20-2000——低于 20 失去聚合意义
    //（拖拽 mousemove 频率全量广播），高于 2000 跟手感尽失
    m_sceneAutoPublishMs = qBound(20, settings.value("Network/SceneAutoPublishMs",
                                                     AppConfigs::SCENE_AUTO_PUBLISH_MS).toInt(), 2000);
    // headless（MergeLink Runtime）时间轴自动回放循环开关（默认开：无人值守场景
    // 播完回零续播；false = 播完停止）
    m_headlessTimelineLoop = settings.value("Runtime/HeadlessTimelineLoop", true).toBool();
    // 界面语言（zh/en/ja/zh_TW/fr，见 SettingWidget 语言下拉）；非法值一律回退 "zh"
    m_language = settings.value("General/Language", QStringLiteral("zh")).toString();
    static const QStringList kKnownLanguages = {
        QStringLiteral("zh"), QStringLiteral("en"), QStringLiteral("ja"),
        QStringLiteral("zh_TW"), QStringLiteral("fr"),
    };
    if (!kKnownLanguages.contains(m_language)) m_language = QStringLiteral("zh");

    // 导入视频默认处理（ask/hap5/original/fap，未知值回退 ask）
    m_importTranscodeMode = settings.value("General/ImportTranscodeMode",
                                           QStringLiteral("ask")).toString();
    if (m_importTranscodeMode != QLatin1String("hap5") &&
        m_importTranscodeMode != QLatin1String("original") &&
        m_importTranscodeMode != QLatin1String("fap")) {
        m_importTranscodeMode = QStringLiteral("ask");
    }
    // 预览回放帧率上限（fps）：0=不限（原始 30~60fps 手感），默认 15
    //（编辑预览降质换性能——解码/合成/上传随提交率线性降载）；钳 0-60
    //（>60 无意义，泵节拍 33ms 已把物理上限压在 ~30fps，负值即不限）
    m_previewFpsCap = qBound(0, settings.value("General/PreviewFpsCap", 15).toInt(), 60);
}

void ConfigManager::createDefaultConfig()
{
    // Defaults are already set in constructor initialization list
    saveConfig();
}

void ConfigManager::saveConfig()
{
    QSettings settings(m_configPath, QSettings::IniFormat);

    // General
    settings.setValue("General/MaxRecentFiles", m_maxRecentFiles);
    settings.setValue("General/DefaultDarkTheme", m_defaultDarkTheme);
    settings.setValue("General/RecentFiles", m_recentFiles);

    // Network
    settings.setValue("Network/HttpServerPort", m_httpServerPort);
    settings.setValue("Network/ExtraFeedbackHost", m_extraFeedbackHost);
    settings.setValue("Network/ExtraFeedbackPort", m_extraFeedbackPort);
    settings.setValue("Network/ExtraControlPort", m_extraControlPort);
    settings.setValue("Network/OscInternalControlHost", m_oscInternalControlHost);
    settings.setValue("Network/OscEnabled", m_oscEnabled);
    settings.setValue("Network/MqttEnabled", m_mqttEnabled);
    settings.setValue("Network/RestApiEnabled", m_restApiEnabled);
    settings.setValue("Network/MqttHost", m_mqttHost);
    settings.setValue("Network/MqttPort", m_mqttPort);
    settings.setValue("Network/MqttUsername", m_mqttUsername);
    settings.setValue("Network/MqttPassword", m_mqttPassword);
    settings.setValue("Network/MqttControlTopic", m_mqttControlTopic);
    settings.setValue("Network/MqttFeedbackTopic", m_mqttFeedbackTopic);
    settings.setValue("Network/WebAccessPassword", m_webAccessPassword);
    // Log
    settings.setValue("Log/MaxLogEntries", m_MaxLogEntries);
    settings.setValue("Log/MaxLogSaveEntries", m_MaxLogSaveEntries);
    // Autosave
    settings.setValue("Autosave/Enabled", m_autosaveEnabled);
    settings.setValue("Autosave/IntervalSeconds", m_autosaveIntervalSeconds);
    // 启动恢复提示开关（默认开；测试场景可关）
    settings.setValue("Autosave/RecoveryPrompt", m_recoveryPromptEnabled);
    // Timestamp
    settings.setValue("Timestamp/FrameRate", AppConfigs::TIMESTAMP_FRAME_RATE);
    settings.setValue("Timestamp/AudioOutputDelayFrames", m_audioOutputDelayFrames);
    settings.setValue("License/Code", m_licenseCode);
    // Art-Net 多源合并策略
    settings.setValue("Network/ArtnetMergeMode", m_artnetMergeMode);
    // Art-Net 发送节拍频率（Hz）
    settings.setValue("Network/ArtnetSendFps", m_artnetSendFps);
    // 场景自动下发节流间隔（ms）
    settings.setValue("Network/SceneAutoPublishMs", m_sceneAutoPublishMs);
    // headless 时间轴自动回放循环开关
    settings.setValue("Runtime/HeadlessTimelineLoop", m_headlessTimelineLoop);
    // 界面语言（zh/en/ja/zh_TW/fr，切换后重启生效）
    settings.setValue("General/Language", m_language);
    settings.setValue("General/ImportTranscodeMode", m_importTranscodeMode);
    // 预览回放帧率上限（fps，0=不限）
    settings.setValue("General/PreviewFpsCap", m_previewFpsCap);

    settings.sync();
}

void ConfigManager::updateConfig(const QJsonObject& newConfig)
{
    if (newConfig.contains("MaxRecentFiles")) m_maxRecentFiles = newConfig["MaxRecentFiles"].toInt();
    if (newConfig.contains("HttpServerPort")) m_httpServerPort = newConfig["HttpServerPort"].toInt();
    if (newConfig.contains("ExtraFeedbackHost")) m_extraFeedbackHost = newConfig["ExtraFeedbackHost"].toString();
    if (newConfig.contains("ExtraFeedbackPort")) m_extraFeedbackPort = newConfig["ExtraFeedbackPort"].toInt();
    if (newConfig.contains("ExtraControlPort")) m_extraControlPort = newConfig["ExtraControlPort"].toInt();
    if (newConfig.contains("OscInternalControlHost")) m_oscInternalControlHost = newConfig["OscInternalControlHost"].toString();
    if (newConfig.contains("DefaultDarkTheme")) m_defaultDarkTheme = newConfig["DefaultDarkTheme"].toBool();
    if (newConfig.contains("MaxLogEntries")) {
        m_MaxLogEntries = qBound(1, newConfig["MaxLogEntries"].toInt(), 10000);
    }
    if (newConfig.contains("MaxLogSaveEntries")) {
        m_MaxLogSaveEntries = qBound(1, newConfig["MaxLogSaveEntries"].toInt(), 3650);
    }
    if (newConfig.contains("OscEnabled")) m_oscEnabled = newConfig["OscEnabled"].toBool();
    if (newConfig.contains("MqttEnabled")) m_mqttEnabled = newConfig["MqttEnabled"].toBool();
    if (newConfig.contains("RestApiEnabled")) m_restApiEnabled = newConfig["RestApiEnabled"].toBool();
    if (newConfig.contains("MqttHost")) m_mqttHost = sanitizeMqttHost(newConfig["MqttHost"].toString());
    if (newConfig.contains("MqttPort")) m_mqttPort = newConfig["MqttPort"].toInt();
    if (newConfig.contains("MqttUsername")) m_mqttUsername = newConfig["MqttUsername"].toString();
    if (newConfig.contains("MqttPassword")) m_mqttPassword = newConfig["MqttPassword"].toString();
    if (newConfig.contains("MqttControlTopic")) m_mqttControlTopic = newConfig["MqttControlTopic"].toString();
    if (newConfig.contains("MqttFeedbackTopic")) m_mqttFeedbackTopic = newConfig["MqttFeedbackTopic"].toString();
    if (newConfig.contains("WebAccessPassword")) m_webAccessPassword = newConfig["WebAccessPassword"].toString();
    if (newConfig.contains("AutosaveEnabled")) m_autosaveEnabled = newConfig["AutosaveEnabled"].toBool();
    if (newConfig.contains("RecoveryPromptEnabled")) m_recoveryPromptEnabled = newConfig["RecoveryPromptEnabled"].toBool();
    if (newConfig.contains("AutosaveIntervalSeconds")) {
        m_autosaveIntervalSeconds = qBound(5, newConfig["AutosaveIntervalSeconds"].toInt(), 3600);
    }
    m_timestampFrameRate = AppConfigs::TIMESTAMP_FRAME_RATE;
    if (newConfig.contains("AudioOutputDelayFrames")) {
        m_audioOutputDelayFrames = qBound(0, newConfig["AudioOutputDelayFrames"].toInt(), 16);
    }
    if (newConfig.contains("LicenseCode")) m_licenseCode = newConfig["LicenseCode"].toString();
    if (newConfig.contains("ArtnetMergeMode")) {
        m_artnetMergeMode = qBound(0, newConfig["ArtnetMergeMode"].toInt(), 1);
    }
    if (newConfig.contains("ArtnetSendFps")) {
        m_artnetSendFps = qBound(1, newConfig["ArtnetSendFps"].toInt(), 100);
    }
    if (newConfig.contains("ImportTranscodeMode")) {
        const QString mode = newConfig["ImportTranscodeMode"].toString();
        m_importTranscodeMode = (mode == QLatin1String("hap5") ||
                                 mode == QLatin1String("original") ||
                                 mode == QLatin1String("fap"))
                                    ? mode : QStringLiteral("ask");
    }

    saveConfig();
}
