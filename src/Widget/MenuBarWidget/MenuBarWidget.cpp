//
// Created by bwll1 on 2024/9/25.
//

#include "MenuBarWidget.h"
#include <QProcess>
#include <QMessageBox>
#include <QDesktopServices>
#include <QFile>
#include <QKeySequence>
#include "AboutWidget.hpp"
#include <QFileInfo>
#include <QMessageBox>
#include <QProcess>
#include "Common/AppConfig/ConfigManager.h"
#include "Common/ProcessGuard/JobGuard.hpp"

namespace {

/** @brief 设置应用级快捷键（焦点在子控件时仍生效） */
void setAppShortcut(QAction* action, const QKeySequence& sequence)
{
    if (!action) {
        return;
    }
    action->setShortcut(sequence);
    action->setShortcutContext(Qt::ApplicationShortcut);
}

void setupMenuShortcuts(MenuBarWidget* bar)
{
    setAppShortcut(bar->loadAction, QKeySequence::Open);
    setAppShortcut(bar->saveAction, QKeySequence::Save);
    setAppShortcut(bar->saveAsAction, QKeySequence::SaveAs);
    setAppShortcut(bar->exitAction, QKeySequence::Quit);

    setAppShortcut(bar->Clear_dataflow, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Delete));
    setAppShortcut(bar->lockAction, QKeySequence(Qt::CTRL | Qt::Key_L));
    setAppShortcut(bar->clearAction, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_C));
    setAppShortcut(bar->Setting, QKeySequence(Qt::CTRL | Qt::Key_Comma));

    setAppShortcut(bar->restoreLayout, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R));
    setAppShortcut(bar->saveLayout, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_L));

    setAppShortcut(bar->pluginsManagerAction, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P));
    setAppShortcut(bar->pluginsFloderAction, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_P));

    setAppShortcut(bar->WebInterface, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_H));
    setAppShortcut(bar->helpAction, QKeySequence::HelpContents);
}

} // namespace

MenuBarWidget::MenuBarWidget(QWidget *parent) : QMenuBar(parent) {
    this->setFont(QApplication::font());
    setupMenu();
}

void MenuBarWidget::setupMenu() {
    // 【i18n 2026-11-28】全部界面文本包 tr()：源文即中文，英文界面由 flow_en.qm 提供译文
    Files_menu = this->addMenu(tr("文件"));
    Files_menu->setWindowFlags(Files_menu->windowFlags() | Qt::NoDropShadowWindowHint);
    Files_menu->setAttribute(Qt::WA_TranslucentBackground, false);
    loadAction = Files_menu->addAction(QIcon(":/icons/icons/folder.png"),tr("打开文件"));
    recentFilesMenu = Files_menu->addMenu(QIcon(":/icons/icons/history.png"),tr("最近打开"));
    recentFilesMenu->setWindowFlags(recentFilesMenu->windowFlags() | Qt::NoDropShadowWindowHint);
    recentFilesMenu->setAttribute(Qt::WA_TranslucentBackground, false);

    // Dynamic initialization of recent file actions based on ConfigManager
    int maxFiles = ConfigManager::instance().getMaxRecentFiles();
    for (int i = 0; i < maxFiles; ++i) {
        QAction* action = new QAction(this);
        action->setVisible(false);
        recentFileActs.append(action);
        
        // 将动作加入子菜单
        recentFilesMenu->addAction(action);
        // 点击后发出路径信号，由 MainWindow 处理实际打开
        connect(action, &QAction::triggered, this, [this, action]() {
            emit recentFileTriggered(action->data().toString());
        });
    }
    Files_menu->addSeparator();

    saveAction = Files_menu->addAction(QIcon(":/icons/icons/save.png"),tr("保存"));
    saveAsAction = Files_menu->addAction(QIcon(":/icons/icons/saveAs.png"),tr("保存为"));
    Files_menu->addSeparator();
    exitAction = Files_menu->addAction(QIcon(":/icons/icons/exit.png"),tr("退出"));

    Edit_menu=this->addMenu(tr("编辑"));
    Edit_menu->setWindowFlags(Edit_menu->windowFlags() | Qt::NoDropShadowWindowHint);
    Edit_menu->setAttribute(Qt::WA_TranslucentBackground, false);
    //清空数据流
    Clear_dataflow=Edit_menu->addAction(QIcon(":/icons/icons/delete_database.png"),tr("清空数据流"));
    lockAction = Edit_menu->addAction(QIcon(":/icons/icons/unlock.png"),tr("编辑模式"));
    lockAction->setCheckable(true);
    lockAction->setIcon(lockAction->isChecked()?QIcon(":/icons/icons/lock.png"):QIcon(":/icons/icons/unlock.png"));
    connect(lockAction, &QAction::toggled, [this](bool checked) {
        this->lockAction->setIcon(checked?QIcon(":/icons/icons/lock.png"):QIcon(":/icons/icons/unlock.png"));
    });

    clearAction = Edit_menu->addAction(QIcon(":/icons/icons/clear.png"),tr("清空日志"));
    Edit_menu->addSeparator();
    Setting=Edit_menu->addAction(tr("系统设置"));
    Setting->setIcon(QIcon(":/icons/icons/setting.png"));
    connect(Setting, &QAction::triggered, this, &MenuBarWidget::showSetting);

    View_menu=this->addMenu(tr("视图"));
    View_menu->setWindowFlags(View_menu->windowFlags() | Qt::NoDropShadowWindowHint);
    View_menu->setAttribute(Qt::WA_TranslucentBackground, false);

    views=View_menu->addMenu(QIcon(":/icons/icons/statistics.png"),tr("显示窗口"));
    views->setWindowFlags(views->windowFlags() | Qt::NoDropShadowWindowHint);
    views->setAttribute(Qt::WA_TranslucentBackground, false);

    View_menu->addSeparator();
    restoreLayout=View_menu->addAction(QIcon(":/icons/icons/restore.png"),tr("重置默认布局"));

    saveLayout=View_menu->addAction(QIcon(":/icons/icons/layout.png"),tr("保存为默认布局"));

    Plugins_menu = this->addMenu(tr("插件"));
    Plugins_menu->setWindowFlags(Plugins_menu->windowFlags() | Qt::NoDropShadowWindowHint);
    Plugins_menu->setAttribute(Qt::WA_TranslucentBackground, false);
    pluginsManagerAction = Plugins_menu->addAction(QIcon(":/icons/icons/plugins.png"),tr("插件管理器"));
    pluginsFloderAction =Plugins_menu->addAction(QIcon(":/icons/icons/folder.png"),tr("打开插件文件夹"));

    createNodeAction=new QAction(tr("新建节点"));

    Tool_menu=this->addMenu(tr("工具"));
    Tool_menu->setWindowFlags(Tool_menu->windowFlags() | Qt::NoDropShadowWindowHint);
    Tool_menu->setAttribute(Qt::WA_TranslucentBackground, false);

    WebInterface = Tool_menu->addAction(QIcon(":/icons/icons/home.png"),tr("打开网页控制台"));
    connect(WebInterface, &QAction::triggered, this, &MenuBarWidget::openDashboard);

    ArtnetRecoderToolAction=Tool_menu->addAction(QIcon(":/icons/icons/recoder.png"),tr("Artnet记录器"));
    connect(ArtnetRecoderToolAction, &QAction::triggered, this, [this]() {
        openToolWithArgs("ArtnetRecorder.exe", QStringList());
    });
    systemInfoAction=Tool_menu->addAction(QIcon(":/icons/icons/property.png"),tr("系统信息"));
    connect(systemInfoAction, &QAction::triggered, this, [this]() {
        // 【2026-12-15 工具独立化】hwinfo 采集（厂商 GPU 库加载 + WMI/SMBIOS）移入
        // 独立工具 SysInfoViewer.exe，与主进程隔离；exe 缺失时给出部署提示。
        const QString toolExe =
            QCoreApplication::applicationDirPath() + QStringLiteral("/SysInfoViewer.exe");
        if (QFileInfo::exists(toolExe)) {
            QProcess::startDetached(toolExe, {});
        } else {
            QMessageBox::information(this, tr("系统信息"),
                                     tr("未找到系统信息工具：\n%1\n请确认部署目录包含 SysInfoViewer.exe。").arg(toolExe));
        }
    });


    About_menu=this->addMenu(tr("关于"));
    About_menu->setWindowFlags(About_menu->windowFlags() | Qt::NoDropShadowWindowHint);
    About_menu->setAttribute(Qt::WA_TranslucentBackground, false);
    helpAction=About_menu->addAction(QIcon(":/icons/icons/help.png"),tr("帮助"));
    connect(helpAction, &QAction::triggered, this, &MenuBarWidget::showHelp);

    aboutAction = About_menu->addAction(QIcon(":/icons/icons/about.png"),tr("关于 %1").arg(AppConstants::PRODUCT_NAME));

    connect(aboutAction, &QAction::triggered, this, &MenuBarWidget::showAboutDialog);
    //关于软件窗口
    aboutQtAction = About_menu->addAction(QIcon(":/icons/icons/about.png"),tr("关于 Qt"));
    connect(aboutQtAction, &QAction::triggered, this, &QApplication::aboutQt);
    // 关于qt窗口

    setupMenuShortcuts(this);
}


void MenuBarWidget::openToolWithArgs(const QString& exePath, const QStringList& args) {
    QString fullPath = QCoreApplication::applicationDirPath() + "/" + exePath;

    QProcess *process = new QProcess(this);
    process->setWorkingDirectory(QCoreApplication::applicationDirPath());

    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            process, &QProcess::deleteLater);

    // 【幽灵 socket 治本 2026-11-13】工具进程纳入陪葬 job：Flow 崩溃时工具
    // 不再孤儿续命本进程的 8992/8991/17001/17002 等监听 socket。
    connect(process, &QProcess::started, process, [process]() {
        ms::assignChildToJob(static_cast<unsigned long>(process->processId()));
    });

    if (QFile::exists(fullPath)) {
        process->start(fullPath, args);
    } else {
        QMessageBox::warning(this, "", tr("找不到可执行文件：%1").arg(fullPath));
        process->deleteLater();
    }
}

//软件关于
void MenuBarWidget::showAboutDialog() {

    AboutWidget aboutDialog(":/docs/README.md");
    //    关于窗口显示文档设置
    aboutDialog.exec();
}

//帮助文档
void MenuBarWidget::showHelp() {
    QString helpPath = QCoreApplication::applicationDirPath() + "/html/index.html";
    QDesktopServices::openUrl(QUrl::fromLocalFile(helpPath));
}

void MenuBarWidget::openDashboard() {
    const int port = ConfigManager::instance().getHttpServerPort();
    const QUrl url(QString("http://127.0.0.1:%1/").arg(port));
    QDesktopServices::openUrl(url);
}
/**
 * 函数级注释：更新“最近打开”菜单的显示内容
 * - 显示最多 MaxRecentFiles 项，文本为序号+文件名，tooltip 为完整路径
 * - 如果列表长度不足，隐藏多余条目
 */
void MenuBarWidget::updateRecentFileActions(const QStringList& files) {
    int maxFiles = ConfigManager::instance().getMaxRecentFiles();
    
    // Ensure we have enough actions (in case config changed or initialization differed)
    while (recentFileActs.size() < maxFiles) {
        QAction* action = new QAction(this);
        action->setVisible(false);
        recentFileActs.append(action);
        recentFilesMenu->addAction(action);
        connect(action, &QAction::triggered, this, [this, action]() {
            emit recentFileTriggered(action->data().toString());
        });
    }

    const int count = qMin(files.size(), maxFiles);
    for (int i = 0; i < count; ++i) {
        const QString path = files.at(i);
        const QFileInfo fi(path);
        recentFileActs[i]->setText(fi.fileName());
        recentFileActs[i]->setData(path);
        recentFileActs[i]->setToolTip(path);
        recentFileActs[i]->setVisible(true);
        // 最近文件 1~9：Ctrl+1 … Ctrl+9
        if (i < 9) {
            setAppShortcut(recentFileActs[i],
                           QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + i)));
        } else {
            recentFileActs[i]->setShortcut(QKeySequence());
        }
    }
    for (int j = count; j < recentFileActs.size(); ++j) {
        recentFileActs[j]->setVisible(false);
        recentFileActs[j]->setData(QString());
        recentFileActs[j]->setText(QString());
        recentFileActs[j]->setToolTip(QString());
        recentFileActs[j]->setShortcut(QKeySequence());
    }
}
void MenuBarWidget::showSetting() {
    SettingWidget settingWidget(this);
    settingWidget.exec();
    // 授权状态可能已变（导入授权/清除激活），通知主窗口刷新应用图标
    emit licenseStateChanged();
}
