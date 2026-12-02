// class MediaLibraryWidget
#pragma once

#include <QWidget>
#include <QTreeView>
#include <QMenu>
#include <QVBoxLayout>
#include <QStyledItemDelegate>
#include <QFileDialog>
#include <QDesktopServices>
#include <QUrl>
#include <QProcess>
#include "MediaLibrary/MediaLibrary.h"
#include "MediaLibraryTree.h" // 树视图子类：startDrag 产 urls（拖拽到时间轴）

/**
 * @class MediaLibraryWidget
 * @brief 媒体库控件（Qt Widgets版本）。使用 QTreeView 与 MediaLibraryModel 展示媒体分类与文件，
 *        提供右键菜单操作（导入、删除、清空、打开、定位等）。
 */
class MediaLibraryWidget : public QWidget {
    Q_OBJECT
public:
    /**
     * @brief 构造函数：搭建界面、连接信号、初始化树视图
     */
    explicit MediaLibraryWidget(QWidget* parent = nullptr);

    /**
        * @brief 获取任务列表控件的右键菜单操作列表
        * @return 操作列表（QAction*）
        */
    QList<QAction*> getActions()
    {
        return m_ctxMenu->actions();
    }
signals:
    /**
     * @brief 文件被激活（双击或菜单“打开”）
     */
    void fileActivated(const QString& path);

private slots:
    /**
     * @brief 导入多个文件（打开文件对话框）。
     *        若右键选中了某分组/子项，则将该分组的类型过滤器置顶为默认选项；
     *        入库仍按扩展名自动分类
     */
    void importFiles();

    /**
     * @brief 导入文件夹（仅添加该文件夹下的一层文件）。
     *        若右键选中了某分组/子项，则仅导入该分组扩展名匹配的文件
     */
    void importFolder();

    /**
     * @brief 删除条目：优先右键上下文条目，否则取树视图当前选中项；仅对文件子项生效
     */
    void deleteSelectedItems();

    /**
     * @brief 清空媒体库（保留分组）
     */
    void clearLibrary();

    /**
     * @brief 处理双击：子项打开文件；组节点切换展开
     */
    void onDoubleClicked(const QModelIndex& index);

    /**
     * @brief 右键菜单请求：在光标处弹出菜单（空白、组、子项均支持）
     */
    void onContextMenuRequested(const QPoint& pos);

    // 【2026-11-27 移除】onRowsInserted：子项图标已由 MediaLibrary 写入模型数据
    // （addFileCore 设 DecorationRole），视图侧补挂不再需要

    /**
     * @brief 监听媒体库数据变更并刷新所有显示
     * 函数级注释：当 MediaLibrary 发出 libraryChanged 时，重绑模型对齐显示，
     *            并恢复展开状态与当前条目（不再强制折叠回默认）。
     */
    void onLibraryChanged();


private:
    /**
     * @brief 初始化树视图外观与行为（单选、隐藏表头、图标等）
     */
    void initializeTreeView();
    /**
     * @brief 初始化右键菜单操作（导入、删除、清空、刷新等）
     */
    void initializeContextMenu();
    /**
     * @brief 为所有顶层组与其子项设置复选框：组不勾选，子项可勾选
     */
    void initAllFlag();

    /**
     * @brief 为指定组的所有子项设置复选框
     */
    void setChildrenFlag(QStandardItem* groupItem);

    /**
     * @brief 根据类别值返回组图标（存在则加载）
     */
    QIcon categoryIcon(int cat) const;

    /**
     * @brief 生成指定类别的文件对话框过滤器串（如 "视频 (*.mp4 *.mov ...)"）
     *        扩展名来自 MediaLibrary::categoryExtensions，与自动分类共用同一数据源；
     *        类别无扩展名（Unknown）时返回空串
     */
    QString categoryDialogFilter(MediaLibrary::Category cat) const;

    /**
     * @brief 导入转码决策（2026-12-02 导入转码选项）：候选文件含视频时按
     *        Settings.ini 默认（ask=弹窗选择 / original / hap5）得出转码意图；
     *        用户取消导入返回 false。无视频文件时不打扰直接放行
     */
    bool resolveImportTranscode(MediaLibrary::TranscodeIntent& intent,
                                const QStringList& candidateFiles);

private:
    MediaLibrary* m_model = nullptr;
    MediaLibraryTree* m_tree = nullptr; // 子类视图：文件条目可拖出（urls mime）
    QAction* m_actImportFiles = nullptr;
    QAction* m_actImportFolder = nullptr;
    QAction* m_actDeleteChecked = nullptr;
    QAction* m_actClear = nullptr;
    QAction* m_actRefresh = nullptr;
    QMenu* m_ctxMenu = nullptr;
    QAction* m_actToggle = nullptr;
    QAction* m_actReveal = nullptr;
    QModelIndex m_contextIndex;
    // 右键条目所属的媒体类别（分组指定导入用；空白处为 Unknown）
    MediaLibrary::Category m_contextCategory = MediaLibrary::Category::Unknown;

protected:
    /**
     * @brief 拖拽进入事件：当从资源管理器拖入 URLs 时接受拖拽（Copy）
     */
    void dragEnterEvent(QDragEnterEvent* event) override;

    /**
     * @brief 拖拽移动事件：当拖拽在控件内移动且包含 URLs 时持续接受动作
     */
    void dragMoveEvent(QDragMoveEvent* event) override;

    /**
     * @brief 放置事件：解析 URLs，文件调用 addFiles，文件夹调用 addFolder
     */
    void dropEvent(QDropEvent* event) override;
};

