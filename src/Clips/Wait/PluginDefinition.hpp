// ============================================================================
//  PluginDefinition —— Wait 等待片段插件定义（src/Clips/Wait/）
//
//  【2026-12-07 立项（Gate 拆分定案）】结构对齐 Trigger/Video 插件基准
// （class Plugin : ClipPlugInterface，Q_PLUGIN_METADATA）——编译进独立
//  wait.plugin（bin/plugins/TimeLine/，磁盘驱动零内置兜底）。
//  专属编辑区 = 同目录 WaitClipSection（防呆超时表单，include 只进 cpp）。
//  Wait 不绑定素材（asset_id 恒空，与 Trigger 同款工厂不查 Asset）。
// ============================================================================

#pragma once

#include <QObject>
#include <QWidget>

#include "AbstractClipInterface.h"

// ---- 插件元数据宏区（布局对齐节点 PLUGIN_*；详见 Video/PluginDefinition.hpp）----
#define CLIP_TYPE "Wait"
#define CLIP_DESCRIBE "等待片段（暂停等 GO 续播）"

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

    /// 片段属性面板专属编辑区工厂：Wait 无素材（asset_id 恒空），
    /// 只校验片段上下文存在即建区。
    QWidget* createPropertySection(ms::ClipSectionContext* ctx,
                                   QWidget* parent) override;

    // ---- 类型显示元数据（P2-B 下放）----
    QString clipDisplayName() const override { return tr("等待"); }
    /// 「添加片段」菜单分组（演出流控组——Trigger/Wait/Jump 同组）
    QString clipCategory() const override { return tr("控制"); }
    bool hasMediaBinding() const override { return false; }
    QString bindingHint() const override {
        return tr("（等待片段无需媒体文件）");
    }
    ClipTweenExposure tweenExposure() const override { return {false, {}}; }
};
