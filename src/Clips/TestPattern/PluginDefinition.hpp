// ============================================================================
//  PluginDefinition —— 测试图调试片段插件定义（src/Clips/TestPattern/）
//
//  【2026-12-22 调试片段】文件命名/组织对齐节点插件基准（PluginDefinition
//  .hpp/.cpp + 类型模型独立头）；类名统一 Plugin。业务接口 = BaseClass 的
//  ClipPlugInterface（clipType/createModel/createPropertySection），
//  Q_PLUGIN_METADATA 供 QPluginLoader 识别——编译进独立 testpattern.plugin
// （bin/plugins/TimeLine/，磁盘驱动：删 .plugin = 类型不存在，零内置兜底）。
//  专属编辑区 = 同目录 TestPatternClipSection（include 只进 cpp）。
//  结构详见 Video/PluginDefinition.hpp。
// ============================================================================

#pragma once

#include <QObject>
#include <QWidget>

#include "AbstractClipInterface.h"

// ---- 插件元数据宏区（布局对齐节点 PLUGIN_*；详见 Video/PluginDefinition.hpp）----
#define CLIP_TYPE "TestPattern"
#define CLIP_DESCRIBE "测试图调试片段"

class Plugin : public QObject, public ClipPlugInterface {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID ClipPlugInterface_iid)
    Q_INTERFACES(ClipPlugInterface)
public:
    Plugin();

    /// 类型串（返回 CLIP_TYPE；Add Track 菜单/场景存储/工厂表键）
    QString clipType() const override;

    /// 片段模型工厂（parent 由适配器随后 setParent）
    AbstractClipModel* createModel(qint64 startUs) override;

    /// 片段属性面板专属编辑区工厂（UI 扩展点，2026-11-13 片段插件化）：
    /// 未绑定 TestPattern 素材返回 nullptr（面板只含通用区）；ctx = 宿主
    /// 构造的 ms::ClipSectionContext*（经 void* 穿越基类边界）。
    QWidget* createPropertySection(ms::ClipSectionContext* ctx,
                                   QWidget* parent) override;

    // ---- 类型显示元数据（P2-B 下放 2026-11-17）----
    /// 页 3 页签名（原宿主 kindPageName 表下放）
    QString clipDisplayName() const override { return tr("测试图"); }

    /// 「添加片段」菜单分组（2026-12-07 三级目录）
    QString clipCategory() const override { return tr("调试"); }
    /// 无媒体绑定语义：「指定媒体文件…」对程序化渲染的测试图不适用
    /// （无文件随场景 pb 分发）——图案选择统一归本类型专属区（与 Live
    /// 同口径，2026-11-09 用户定案先例）。
    bool hasMediaBinding() const override { return false; }
};
