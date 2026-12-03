// class HapImportChoiceDialog
#include "HapImportChoiceDialog.h"

#include <QVBoxLayout>
#include <QLabel>
#include <QRadioButton>
#include <QCheckBox>
#include <QPushButton>
#include <QDialogButtonBox>

HapImportChoiceDialog::Result
HapImportChoiceDialog::ask(QWidget* parent, int videoCount, bool ffmpegAvailable)
{
    HapImportChoiceDialog dlg(videoCount, ffmpegAvailable, parent);
    Result res;
    if (dlg.exec() != QDialog::Accepted) {
        res.decision = Decision::Cancel;
        return res;
    }
    res.decision = dlg.m_rbHap5->isChecked() ? Decision::ForceHap5
                 : dlg.m_rbFap->isChecked() ? Decision::ForceFap
                                             : Decision::KeepOriginal;
    res.remember = dlg.m_rememberCheck->isChecked();
    return res;
}

HapImportChoiceDialog::HapImportChoiceDialog(int videoCount, bool ffmpegAvailable,
                                             QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("导入视频"));
    setModal(true);
    setMinimumWidth(420);

    auto* lay = new QVBoxLayout(this);
    lay->setSpacing(12);

    auto* intro = new QLabel(
        tr("本次导入包含 %1 个视频文件。\n"
           "HAP5 编码可被显示端 GPU 直接解码上屏，播放最流畅；"
           "其他编码（含 HAP Q/HapY）只能 CPU 软解，长时间高帧率素材易抖动。\n"
           "FAP 为专有格式：第三方软件无法打开、也无法提取其中的"
           "音视频帧。").arg(videoCount),
        this);
    intro->setWordWrap(true);
    lay->addWidget(intro);

    m_rbHap5 = new QRadioButton(tr("转码为 HAP5（推荐，GPU 直传）"), this);
    m_rbFap = new QRadioButton(tr("转为 FAP（专有格式）"), this);
    m_rbKeep = new QRadioButton(tr("保持原格式导入"), this);
    if (!ffmpegAvailable) {
        // ffmpeg.exe 未找到：转码不可用，禁用并提示（导入不中断）
        m_rbHap5->setEnabled(false);
        m_rbHap5->setToolTip(tr("未找到 ffmpeg.exe，转码不可用"));
        m_rbFap->setEnabled(false);
        m_rbFap->setToolTip(tr("未找到 ffmpeg.exe，转码不可用"));
        m_rbKeep->setChecked(true);
    } else {
        m_rbHap5->setChecked(true);
    }
    lay->addWidget(m_rbHap5);
    lay->addWidget(m_rbFap);
    lay->addWidget(m_rbKeep);

    m_rememberCheck = new QCheckBox(tr("记住为默认，不再询问"), this);
    lay->addWidget(m_rememberCheck);

    auto* btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                      this);
    connect(btns, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(btns);
}
