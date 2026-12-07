// ============================================================================
//  PluginDefinition —— Curve 曲线片段插件定义（src/Clips/Curve/）
//
//  结构对齐 Control/Mapping 插件基准（PluginDefinition.hpp/.cpp；类名统一
//  Plugin）。业务接口 = BaseClass 的 ClipPlugInterface
// （clipType/createModel/createPropertySection），Q_PLUGIN_METADATA 供
//  QPluginLoader 识别——编译进独立 curve.plugin（磁盘驱动）。
//  来源 = 节点体系 TimeLineNode/curveclipmodel.hpp 的 Curve 片段移植
// （CurvePath 向心 Catmull-Rom + 弧长取样 + OSC 表达式发送）。
//  专属编辑区 = 同目录 CurveClipSection（CurveViewport 三维曲线视口 +
//  OSCMessageListWidget 输出消息 + 测试发送）。
//  Curve 不绑定素材（asset_id 恒空）——工厂不查 Asset，与 Control 同款
//  语义；宿主 SceneLoader 侧以 no_media_clip 豁免校验。
// ============================================================================

#pragma once

#include <QObject>
#include <QWidget>

#include "AbstractClipInterface.h"

// ---- 插件元数据宏区（布局对齐节点 PLUGIN_*；详见 Video/PluginDefinition.hpp）----
#define CLIP_TYPE "Curve3D"
#define CLIP_DESCRIBE "三维曲线片段（轨迹 OSC 发送）"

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

    /// 片段属性面板专属编辑区工厂：Curve 无素材（asset_id 恒空），
    /// 只校验片段上下文存在即建区（与 Control 同款）。
    /// ctx = ms::ClipSectionContext*（P3-B 协议类型化）。
    QWidget* createPropertySection(ms::ClipSectionContext* ctx,
                                   QWidget* parent) override;

    // ---- 类型显示元数据（P2-B 下放）----
    /// 页 3 页签名
    QString clipDisplayName() const override { return tr("曲线"); }

    /// 「添加片段」菜单分组（2026-12-07 三级目录）
    QString clipCategory() const override { return tr("控制"); }
    /// 无媒体绑定语义：曲线数据在「曲线」专属页编辑（媒体区隐藏 +
    /// 绑定行说明文案）
    bool hasMediaBinding() const override { return false; }
    QString bindingHint() const override {
        return tr("（曲线片段无需媒体文件）");
    }

    // ---- 动画页暴露面（P4-A schema 化）----
    /// 曲线片段无画布呈现（无 transform 语义）——动画页整页不加
    ClipTweenExposure tweenExposure() const override { return {false, {}}; }
};
