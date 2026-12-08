// ============================================================================
//  PluginDefinition —— Jump 跳转片段插件定义（src/Clips/Jump/）
//
//  【2026-12-07 立项（Gate 拆分定案）】结构对齐 Trigger/Video 插件基准
// ——编译进独立 jump.plugin（bin/plugins/TimeLine/，磁盘驱动）。
// ============================================================================

#pragma once

#include <QObject>
#include <QWidget>

#include "AbstractClipInterface.h"

// ---- 插件元数据宏区（布局对齐节点 PLUGIN_*；详见 Video/PluginDefinition.hpp）----
#define CLIP_TYPE "Jump"
#define CLIP_DESCRIBE "跳转片段（到达即跳 marker）"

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
    QString clipDisplayName() const override { return tr("跳转"); }
    QString clipCategory() const override { return tr("控制"); }
    bool hasMediaBinding() const override { return false; }
    QString bindingHint() const override {
        return tr("（跳转片段无需媒体文件）");
    }
    ClipTweenExposure tweenExposure() const override { return {false, {}}; }
};
