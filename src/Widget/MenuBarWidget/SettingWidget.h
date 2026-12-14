#pragma once

#include <QDialog>
#include <QSpinBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QComboBox>
#include <QLabel>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QStackedWidget>
#include <QString>

#include "../GUI/Elements/IntDragValueWidget/IntDragValueWidget.hpp"
class SettingWidget : public QDialog {
    Q_OBJECT
public:
    explicit SettingWidget(QWidget *parent = nullptr);
    static void showDialog(QWidget* parent);

private slots:
    void saveSettings();

private:
    void loadCurrentSettings();

    // UI Structure
    QListWidget* m_listWidget;
    QStackedWidget* m_stackedWidget;
    QDialogButtonBox* m_buttonBox;

    // General Settings
    IntDragValueWidget* m_maxRecentFilesSpin;
    QComboBox* m_themeCombo; ///< 主题（i18n，浅色/深色 → General/DefaultDarkTheme，随确认保存，重启生效）
    QComboBox* m_languageCombo; ///< 界面语言（i18n，General/Language，随确认保存，重启生效）
    QComboBox* m_importTranscodeCombo; ///< 导入视频默认处理（General/ImportTranscodeMode：ask/hap5/original）
    QCheckBox* m_autosaveEnabledCheck;
    IntDragValueWidget* m_autosaveIntervalSpin;
    QLabel* m_timestampFrameRateLabel;
    IntDragValueWidget* m_audioOutputDelaySpin;
    QComboBox* m_artnetMergeCombo; ///< Art-Net 多源合并策略（HTP/LTP）
    IntDragValueWidget* m_artnetFpsSpin; ///< Art-Net 发送节拍频率（Hz）

    // Network Settings
    IntDragValueWidget* m_httpPortSpin;
    QLineEdit* m_extraFeedbackHostEdit;
    IntDragValueWidget* m_extraFeedbackPortSpin;
    IntDragValueWidget* m_extraControlPortSpin;
    QLineEdit* m_oscInternalHostEdit;
    QCheckBox* m_oscEnabledCheck;
    QCheckBox* m_mqttEnabledCheck;
    QLineEdit* m_mqttHostEdit;
    IntDragValueWidget* m_mqttPortSpin;
    QLineEdit* m_mqttUsernameEdit;
    QLineEdit* m_mqttPasswordEdit;
    QLineEdit* m_mqttControlTopicEdit;
    QLineEdit* m_mqttFeedbackTopicEdit;
    QLineEdit* m_webPasswordEdit;

    // 授权（LicenseClient SDK：激活码生成 .ft 请求 → 导入 .lic → 状态展示）
    QLineEdit* m_activationCodeEdit;   ///< 激活码输入（持久化，生成 .ft 加密请求用）
    QLabel* m_licenseStatusLabel;      ///< 激活状态（载荷摘要 / 未授权 / 无效原因）
    QLabel* m_sdkStatusLabel;          ///< SDK 原生库缺失时的诊断提示
    QPushButton* m_activateNowButton = nullptr; ///< 立即激活（未授权时显示，授权后隐藏）

    void refreshLicenseStatus();
    void pollActivationPageResult();   ///< 轮询 SDK 非阻塞激活页结果（页面结束后刷新状态）       ///< 刷新激活状态显示（配置令牌 > exe 旁 license.lic）

    // Log Settings
    IntDragValueWidget* m_maxLogEntriesSpin;
    IntDragValueWidget* m_maxLogSaveEntriesSpin;
};
