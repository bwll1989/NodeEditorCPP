#include <QtWidgets/QApplication>
#include <QObject>
#include <QStyleFactory>
#include <QScopedPointer>
#include <QCoreApplication>
#include <QMessageBox>
#include <QThread>
#include "Widget/MainWindow/MainWindow.hpp"
#include "Widget/MainWindow/ProjectSnapshotBuilder.hpp"
#include "Widget/SplashWidget/CustomSplashScreen.hpp"
#include "Widget/PluginsMangerWidget/PluginsManagerWidget.hpp"
#include "Common/AppConfig/ConfigManager.h"
#include "Common/AppConfig/LicenseManager.h"
#include "Common/AppConfig/ProjectPersistence.h"
#include "Common/AppConfig/TranslationLoader.h"
#include "platform/CrashDump.hpp" // 崩溃现场捕获（2026-11-13 补挂：此前从未调用，terminate 类静默死亡无 dmp）
#include <QtWebEngineQuick/QtWebEngineQuick>
#include <optional>
/**
 * @brief 生成单实例共享内存的唯一键
 * @return QString 格式为 "Organization_Product" 的稳定键值
 * @note 使用组织名与产品名组合，保证不同产品互不冲突，且应用名变化不影响单实例机制
 */
static QString makeSingleInstanceKey() {
    return QString(AppConstants::COMPANY_NAME) + "_" + QString(AppConstants::PRODUCT_NAME);
}
/**
 * @brief 设置应用程序基本信息
 * 配置应用程序的显示名称、版本号、组织名称和域名
 * @note 版本号来自 ConstantDefines.h 中的 PRODUCT_VERSION
 */
void setupAppInfo() {
    QApplication::setApplicationDisplayName(AppConstants::PRODUCT_NAME);
    QApplication::setApplicationVersion(PRODUCT_VERSION);
    QApplication::setOrganizationName(AppConstants::COMPANY_NAME);
    QApplication::setOrganizationDomain("www.qt.com");
}

/**
 * @brief 检查应用程序是否已经在运行并占有单实例段
 * @param sharedMemory 共享内存对象的引用
 * @param[out] segmentOurs 本次调用是否成功创建了本进程自己的共享内存段
 * @return bool 如果应用程序已经在运行则返回true
 * @note attach 成功 = 已有实例（探测后立即 detach）；attach 失败则尝试
 *       create(1) 占坑，创建失败（并发竞争）同样视同"已在运行"
 */
bool isApplicationRunning(QSharedMemory& sharedMemory, bool* segmentOurs = nullptr) {
    if (segmentOurs) *segmentOurs = false;
    if (sharedMemory.attach()) {
        sharedMemory.detach();
        return true;
    }

    // 创建1byte大小的共享内存段
    if (!sharedMemory.create(1)) {
        qWarning() << "Failed to create shared memory:" << sharedMemory.errorString();
        return true; // 如果创建失败，也认为应用程序已经在运行
    }
    if (segmentOurs) *segmentOurs = true;
    return false;
}

/**
 * @brief 安全关闭启动界面并断开所有相关信号
 * @param splashScreen 启动画面指针
 * @param mainWindow 主窗口指针
 * @note 统一封装关闭逻辑，防止在关闭后仍然接收状态更新导致的多余渲染
 */
static void closeSplashSafely(const QScopedPointer<CustomSplashScreen>& splashScreen,
                              const QScopedPointer<MainWindow>& mainWindow)
{
    if (!splashScreen || !mainWindow) return;

    // 断开状态更新信号，避免关闭后仍绘制
    QObject::disconnect(mainWindow.data(), &MainWindow::initStatus,
                        splashScreen.data(), &CustomSplashScreen::updateStatus);
    QObject::disconnect(mainWindow->pluginsManagerDlg, &PluginsManagerWidget::loadPluginStatus,
                        splashScreen.data(), &CustomSplashScreen::updateStatus);

    // 关闭启动界面
    splashScreen->finish(mainWindow.data());
}

/**
 * @brief 在 Splash 显示前询问是否恢复自动保存
 */
static std::optional<ProjectLoadResolution> promptRecoveryBeforeSplash(const QString& cmdFilePath)
{
    QString promptPath = cmdFilePath;
    if (promptPath.isEmpty()) {
        promptPath = ProjectPersistence::normalizeProjectPath(
            ProjectPersistence::readRecovery().projectPath);
    }

    if (!shouldOfferRecovery(cmdFilePath)) {
        return std::nullopt;
    }

    return resolveProjectLoadPath(promptPath,
                                  nullptr,
                                  RecoveryPromptPolicy::Dialog);
}

/**
 * @brief 应用程序入口函数
 * @param argc 命令行参数数量
 * @param argv 命令行参数数组
 * @return int 程序退出码
 */

int main(int argc, char *argv[])
{
    // 【崩溃现场捕获 2026-11-13】必须最先安装——SetUnhandledExceptionFilter +
    // std::set_terminate 双钩子（terminate 类退出 SEH 抓不到，此前症状：
    // 无 dmp、无 WER 对话框的瞬时闪退）。dump 落 exe 同目录 crash-*.dmp。
    installCrashDump();

    // 设置Qt属性，禁用原生小部件兄弟关系创建
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    // 设置Qt属性，共享OpenGL上下文
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    // 设置Qt属性，启用高DPI支持
    // 设置高DPI支持
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    // 创建Qt应用程序实例
    QApplication app(argc, argv);
    app.setApplicationName(AppConstants::PRODUCT_NAME);
    // 应用级图标：任务栏、标题栏左上角、系统托盘等共用
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/icons/Flow.png")));
    // ImageGpuUpload 不在启动时 warmup：首次创建 OpenGL 上下文会拉起约百兆级 GPU 驱动工作集。
    // 各图像节点构造 / upload/runGl 时会经 ensureContext() 懒创建，空工程无需提前付费。
    // 设置工作目录为可执行文件所在目录
    QDir::setCurrent(QCoreApplication::applicationDirPath());

    // 设置应用程序基本信息
    setupAppInfo();
    // 【授权 2026-12-24】启动即向 SDK 注入产品编码/版本编码（lc_set_app_info）：
    // SDK 2026-12-16 起校验 .lic 时逐字比对 productCode/editionCode，未注入则
    // 恒报「请先传入产品名称和版本号」→ 扫码激活成功后重启又显示未激活的根因。
    // 必须在首次 isAuthorized()（图标/插件门控）之前完成。
    LicenseManager::initAppInfo();
    // 【i18n 2026-11-28】按 General/Language 加载翻译（"en" → flow_en.qm）；
    // 必须在首个窗口/控件构造前装入，否则构造期写入的文本无法命中译文
    TranslationLoader::installAppTranslators();
    // 【已临时禁用】异常退出检测（2026-11-12）：不再在启动时读/写 Recovery/LastShutdownClean 标志，
    // g_previousShutdownWasClean 保持默认 true，shouldOfferRecovery() 直接短路，
    // 启动时不会再弹“检测到上次异常退出”的恢复对话框（无头模式 AutoRestore 同样被闸门拦下）。
    // 恢复方法：取消下一行注释即可。
    ProjectPersistence::onApplicationStartup();

    // 设置应用程序样式
    QApplication::setStyle(QStyleFactory::create("Fusion"));

    // 解析命令行参数
    QCommandLineParser parser;
    parser.setApplicationDescription(AppConstants::FILE_DESCRIPTION);
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument("file", QCoreApplication::translate("Bootstrap", "要打开的文件路径"));
    QCommandLineOption restartDelayOpt("restart-delay-ms", QCoreApplication::translate("Bootstrap", "自重启启动前延迟毫秒（避免单实例冲突）"), "ms");
    parser.addOption(restartDelayOpt);
    parser.process(app);

    // 可选：自重启时延迟一段时间再进行单实例检测，确保旧进程已退出
    int restartDelayMs = 0;
    if (parser.isSet(restartDelayOpt)) {
        bool ok = false;
        restartDelayMs = parser.value(restartDelayOpt).toInt(&ok);
        if (!ok) restartDelayMs = 0;
    }
    restartDelayMs = qBound(0, restartDelayMs, 5000);
    if (restartDelayMs > 0) {
        QThread::msleep(static_cast<unsigned long>(restartDelayMs));
    }

    // 检查应用程序是否已经在运行（GUI 与 headless 互斥）
    // 【重启竞态防御 2026-11-18】--restart-delay-ms 场景 = restartAndOpenFlow
    // 自重启链路的子进程：旧进程可能仍在退出中（旧版崩溃后 WER 收尾会拖住
    // 进程数秒，QSharedMemory 随进程存活）——若立即判"已在运行"会弹模态框
    // 等用户点击，重启链路僵死，任务栏留下第二个 0.3MB 的"僵尸 Flow.exe"
    // （2026-11-18 崩溃实证的另一半现象）。现改为：重启场景下有限轮询
    // （最多 4s）等旧进程释放，超时才判"已在运行"。
    QSharedMemory sharedMemory(makeSingleInstanceKey());
    bool segmentOurs = false;
    bool alreadyRunning = isApplicationRunning(sharedMemory, &segmentOurs);
    for (int i = 0; alreadyRunning && restartDelayMs > 0 && i < 40; ++i) {
        QThread::msleep(100); // 40×100ms = 4s 上限
        alreadyRunning = isApplicationRunning(sharedMemory, &segmentOurs);
    }
    if (alreadyRunning || !segmentOurs) {
        QMessageBox::warning(nullptr, "", QCoreApplication::translate("Bootstrap", "应用程序已经在运行中。"));
        return 1;
    }

    const QStringList positionalArgs = parser.positionalArguments();
    const QString cmdFilePath = positionalArgs.isEmpty() ? QString() : positionalArgs.first();

    // 在 Splash 之前弹出恢复对话框
    const std::optional<ProjectLoadResolution> startupRecovery =
        promptRecoveryBeforeSplash(cmdFilePath);

    // 创建启动画面
    QScopedPointer<CustomSplashScreen> splashScreen(new CustomSplashScreen());
    splashScreen->updateStatus(QCoreApplication::translate("Bootstrap", "正在准备打开程序..."));
    
    // 创建主窗口
    QScopedPointer<MainWindow> mainWindow(new MainWindow());
    
    // 连接初始化状态信号到启动画面（仅用于启动阶段的文字提示）
    QObject::connect(mainWindow.data(), &MainWindow::initStatus,
                     splashScreen.data(), &CustomSplashScreen::updateStatus);
    
    // 初始化主窗口
    mainWindow->init();
    
    // 插件加载状态也显示在启动画面
    QObject::connect(mainWindow->pluginsManagerDlg, &PluginsManagerWidget::loadPluginStatus,
                     splashScreen.data(), &CustomSplashScreen::updateStatus);


    // 加载插件和初始化节点列表（保持原有顺序）
    mainWindow->pluginsManagerDlg->loadPluginsFromFolder();
    // mainWindow->initNodelist();
    
    if (startupRecovery.has_value()) {
        mainWindow->applyStartupLoadResolution(*startupRecovery, cmdFilePath);
    } else if (!cmdFilePath.isEmpty()) {
        mainWindow->loadFileFromPath(cmdFilePath);
    }

    // 所有都处理完成后再显示主窗口，并关闭启动界面
    mainWindow->showMaximized();

    closeSplashSafely(splashScreen, mainWindow);

    // 【2026-12-07 SEH 过滤器终挂】CEF/crashpad 等启动后期会覆盖首装的
    // 未处理异常过滤器（症状：c0000005 类崩溃零 dmp）——事件循环前重挂
    // 一次，保证我们的过滤器最终生效（installCrashDump 重入安全）。
    installCrashDump();

    // 启动应用程序事件循环
    int result = app.exec();

    // 完成后分离共享内存
    sharedMemory.detach();

    return result;
}
