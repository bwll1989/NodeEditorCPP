// ============================================================================
//  PluginDefinition —— Condition 条件跳转片段插件定义（src/Clips/Condition/）
//
//  【2026-12-24 立项】结构对齐 Jump 插件基准（Gate 家族第三员：
//  Wait=暂停、Jump=直跳、Condition=条件二分跳）——编译进独立
//  condition.plugin（bin/plugins/TimeLine/，磁盘驱动）。
// ============================================================================

#pragma once

#include <QObject>
#include <QWidget>

#include "AbstractClipInterface.h"

// ---- 插件元数据宏区（布局对齐节点 PLUGIN_*；详见 Video/PluginDefinition.hpp）----
#define CLIP_TYPE "Condition"
#define CLIP_DESCRIBE "条件跳转片段（按 StatusContainer 状态二分跳转）"

class Plugin : public QObject, public ClipPlugInterface {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID ClipPlugInterface_iid)
    Q_INTERFACES(ClipPlugInterface)
public:
    Plugin();

    QString clipType() const override;
    AbstractClipModel* createModel(qint64 startUs) override;
    QWidget* createPropertySection(ms::ClipSectionContext* ctx,
                                   QWidget* parent) override;

    // ---- 类型显示元数据（P2-B 下放）----
    QString clipDisplayName() const override { return tr("条件"); }
    QString clipCategory() const override { return tr("控制"); }
    bool hasMediaBinding() const override { return false; }
    QString bindingHint() const override {
        return tr("（条件片段无需媒体文件）");
    }
    ClipTweenExposure tweenExposure() const override { return {false, {}}; }
};
