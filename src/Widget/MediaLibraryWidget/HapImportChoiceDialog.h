// ============================================================================
//  HapImportChoiceDialog —— 导入视频转码选择弹窗（2026-12-02 导入转码选项）
//
//  导入含视频文件的批次时弹出一次：选择「转码为 HAP5」（推荐，显示端 GPU
//  直传）、「转为 FAP（专有格式，防第三方打开）」或「保持原格式
//  导入」，可勾选「记住为默认，不再询问」持久化到
//  Settings.ini General/ImportTranscodeMode。ffmpeg 未就位时禁用转码项。
//  仅视频类文件触发；图片/音频等不打扰直接导入。
// ============================================================================

#pragma once

#include <QDialog>

class QCheckBox;
class QRadioButton;

class HapImportChoiceDialog : public QDialog {
    Q_OBJECT
public:
    enum class Decision {
        Cancel,        ///< 用户取消本次导入
        KeepOriginal,  ///< 保持原格式导入
        ForceHap5,     ///< 转码为 HAP5 后入库
        ForceFap,     ///< 转码为 HAP5 再封装为 .fap（Flow 专用格式）后入库
    };
    Q_ENUM(Decision)

    /// 决策 + 是否记住默认（弹窗收集的完整结果）
    struct Result {
        Decision decision = Decision::Cancel;
        bool remember = false;
    };

    /**
     * @brief 模态弹出导入转码选择；返回用户决策
     * @param parent 父窗口
     * @param videoCount 本次导入的视频文件数（仅用于文案）
     * @param ffmpegAvailable false 时禁用「转码为 HAP5」（ffmpeg.exe 未找到）
     */
    static Result ask(QWidget* parent, int videoCount, bool ffmpegAvailable);

private:
    explicit HapImportChoiceDialog(int videoCount, bool ffmpegAvailable,
                                   QWidget* parent = nullptr);

    QRadioButton* m_rbHap5 = nullptr;
    QRadioButton* m_rbFap = nullptr;
    QRadioButton* m_rbKeep = nullptr;
    QCheckBox* m_rememberCheck = nullptr;
};
