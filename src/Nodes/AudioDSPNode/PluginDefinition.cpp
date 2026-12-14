/**
 * @file PluginDefinition.cpp
 * @brief AudioDSPNode：扫描 plugins/Faust/*.dsp → 每文件注册一个节点类型
 *
 * 注册方式与 VST3PluginNode::registerVst3Plugin 一致：
 * - 节点名 = 文件 baseName（如 pan.dsp → "Pan"）
 * - 工厂捕获文件绝对路径，创建 FaustDataModel 后立即 loadFile 自动加载
 * - 分类 "Audio"，节点库中与 VST3 插件并列展示
 */

#include "PluginDefinition.hpp"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include "FaustDataModel.hpp"

Plugin::Plugin()
{}

Plugin::~Plugin() = default;

QString Plugin::ensurePluginDirectory() const
{
    // 优先使用应用程序目录下的 plugins/Faust；创建失败回退到用户文档目录
    const QString appDir = QCoreApplication::applicationDirPath();
    QString pluginDir = QDir(appDir).absoluteFilePath(QStringLiteral("plugins/Faust"));

    QDir dir(pluginDir);
    if (!dir.exists()) {
        if (dir.mkpath(pluginDir)) {
            qDebug() << "AudioDSPNode: creating plugin directory:" << pluginDir;
        } else {
            qWarning() << "AudioDSPNode: failed to create plugin directory:" << pluginDir;
            const QString userDir = QStandardPaths::writableLocation(
                QStandardPaths::StandardLocation::DocumentsLocation);
            pluginDir = QDir(userDir).absoluteFilePath(QStringLiteral("plugins/Faust"));
            QDir(pluginDir).mkpath(pluginDir);
        }
    }
    return pluginDir;
}

QStringList Plugin::scanDspFiles() const
{
    const QString pluginDir = ensurePluginDirectory();
    QDir dir(pluginDir);
    QStringList result;
    const QFileInfoList entries = dir.entryInfoList(
        QStringList{QStringLiteral("*.dsp")}, QDir::Files, QDir::Name);
    for (const QFileInfo& info : entries) {
        result.append(info.absoluteFilePath());
    }
    qDebug() << "AudioDSPNode: found" << result.size() << "dsp file(s) in" << pluginDir;
    return result;
}

void Plugin::registerDataModels(std::shared_ptr<QtNodes::NodeDelegateModelRegistry>& reg)
{
    assert(reg);
    const QStringList dspFiles = scanDspFiles();
    for (const QString& path : dspFiles) {
        registerDspFile(reg, path);
    }
}

void Plugin::registerDspFile(std::shared_ptr<QtNodes::NodeDelegateModelRegistry>& reg,
                             const QString& absolutePath) const
{
    const QFileInfo fileInfo(absolutePath);
    const QString nodeName = fileInfo.baseName();

    // 工厂捕获路径副本；创建模型 → 设置节点标题 → 自动加载编译
    auto factory = [absolutePath, nodeName]() -> std::unique_ptr<QtNodes::NodeDelegateModel> {
        // fixedFile=true：隐藏文件选择/刷新控件，节点即文件
        auto model = std::make_unique<Nodes::FaustDataModel>(/*fixedFile=*/true);
        model->Caption = nodeName;
        if (!model->loadFile(absolutePath)) {
            // 编译失败节点仍保留在库中，错误信息显示在节点面板内
            model->Caption = nodeName + QStringLiteral(" (!)");
        }
        return model;
    };

    reg->registerFactory(nodeName, factory, QStringLiteral("Audio"));
    qDebug() << "AudioDSPNode: registered dsp node" << nodeName << "<-" << absolutePath;
}



