#pragma once

/**
 * @file PluginDefinition.hpp
 * @brief AudioDSPNode 插件入口（Qt PluginInterface）
 *
 * 与 VST3PluginNode 相同的使用方式：
 * 启动时扫描 <exe目录>/plugins/Faust 下的所有 .dsp 文件，
 * 每个文件注册为一个独立节点类型（节点名 = 文件名，分类 Audio）。
 * 节点本体复用 FaustNode 的 FaustDataModel（JIT 编译 + 动态参数面板 + 音频端口）。
 */

#include <QObject>
#include <QStringList>
#include <QtNodes/NodeDelegateModelRegistry>
#include <QtNodes/PluginInterface>

#ifdef AudioDSPNode_EXPORTS
#define DLL_EXPORT Q_DECL_EXPORT
#else
#define DLL_EXPORT Q_DECL_IMPORT
#endif

#define PLUGIN_NAME "AudioDSPNode"
#ifndef PLUGIN_VERSION
#define PLUGIN_VERSION "dev"
#endif
#define PLUGIN_DESCRIBE QT_TRANSLATE_NOOP("Plugin", "AudioDSP：自动扫描 plugins/Faust 目录，每个 .dsp 注册为一个音频处理节点")
#define PLUGIN_TAG "Audio"

class DLL_EXPORT Plugin
    : public QObject
    , public QtNodes::PluginInterface
{
    Q_OBJECT
    Q_INTERFACES(QtNodes::PluginInterface)
    Q_PLUGIN_METADATA(IID PLUGIN_NAME)

public:
    Plugin();
    ~Plugin() override;

    QString name() const override { return PLUGIN_NAME; }
    QString version() const override { return PLUGIN_VERSION; }
    QString describe() const override { return tr(PLUGIN_DESCRIBE); }
    QString tag() const override { return PLUGIN_TAG; }
    bool NeedAuthorized() const override { return false; }
    void registerDataModels(std::shared_ptr<QtNodes::NodeDelegateModelRegistry>& reg) override;

private:
    /** 获取并确保 plugins/Faust 目录存在（不存在则创建，与 VST3 目录策略一致） */
    QString ensurePluginDirectory() const;
    /** 扫描目录下全部 .dsp 文件（绝对路径列表） */
    QStringList scanDspFiles() const;
    /** 为单个 .dsp 文件注册节点工厂 */
    void registerDspFile(std::shared_ptr<QtNodes::NodeDelegateModelRegistry>& reg,
                         const QString& absolutePath) const;
};

