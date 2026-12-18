// class MediaLibraryWidget
#include "MediaLibraryWidget.h"
#include "MediaLibraryTree.h"
#include "MediaProgressDelegate.h"
#include "HapImportChoiceDialog.h"
#include "Common/ProcessGuard/SpawnNoInherit.hpp"  // bInheritHandles=FALSE 派生（幽灵 socket 修复）
#include "Common/AppConfig/ConfigManager.h"
#include "MediaLibrary/VideoTranscoder.h"  // ffmpeg.exe 定位（转码可用性检测）
#include "fap/FapRemux.hpp"              // .fap 专用格式封装（转码产物 remux 钩子）
#include <QDebug>
#include <QStandardItem>
#include <QApplication>
#include <QMessageBox>
#include <qevent.h>
#include <QHeaderView>
#include <QFileInfo>
#include <QMimeData>
#include <QSet>
#include <QSet>
#include <QFile>
#include <algorithm>

/**
 * @brief 构造函数：搭建界面、连接信号、初始化树视图
 */
MediaLibraryWidget::MediaLibraryWidget(QWidget* parent)
    : QWidget(parent) {
    // 模型
    m_model =MediaLibrary::instance();

    // 【2026-12-02 .fap】安装转码产物入库过滤钩子：HAP5 MOV → .fap 专用格式
    // （MediaManger.dll 不依赖 MediaCore，remux 由主程序层执行；失败回退原
    // MOV 入库不丢素材）。是否 remux 由 MediaLibrary 按文件记录的 FAP 意图
    // 决定（maybeTranscode(ForceFap) 标记，consumeFapIntent 消费）。
    // 【2026-12-03】out 为空 = 源已是 Hap1/Hap5 跳过转码：此时对源 MOV 直接
    // remux（零转码封装）；直通时返回空串 = 调用方不动作（与原跳过语义一致）
    MediaLibrary::setTranscodeOutFilter(
        [](const QString& src, const QString& out) -> QString {
            const bool fap = MediaLibrary::consumeFapIntent(src);
            if (!fap) return out;  // 非 FAP 意图：直通（跳过时 out 空 = 不动作）
            const QString prod = out.isEmpty() ? src : out;
            if (!prod.endsWith(QLatin1String(".mov"), Qt::CaseInsensitive)) {
                qInfo() << "ms-library: FAP packaging skipped (not a MOV product):" << prod;
                return out;
            }
            const QFileInfo fi(prod);
            const QString fapPath = fi.absolutePath() + QLatin1Char('/') +
                                     fi.completeBaseName() + QStringLiteral(".fap");
            const auto res = fap::remuxMovToFap(prod.toUtf8().toStdString(),
                                                  fapPath.toUtf8().toStdString());
            if (res.err == fap::Err::Ok) {
                QFile::remove(prod);  // 封装成功：删中间 MOV/源 MOV，只留 .fap
                qInfo() << "ms-library: FAP packaging done:" << fapPath;
                return fapPath;
            }
            // 封装失败：回退（转码路径回退 MOV 入库；跳过路径返回空串不动作）
            qWarning() << "ms-library: FAP packaging failed, falling back:"
                       << QString::fromStdString(res.message);
            return out;
        });

    // 树视图（2026-11-15：MediaLibraryTree 子类——startDrag 产 urls mime，
    // 文件条目可直接拖到时间轴轨道落片段，与资源管理器拖入同一链路）
    m_tree = new MediaLibraryTree(this);
    m_tree->setModel(m_model);
    // 条目进度条 delegate（2026-11-27：导入复制/视频转码共用的背景进度显示）
    m_tree->setItemDelegate(new MediaProgressDelegate(m_tree));
    initializeTreeView();

    // [新增] 监听媒体库的整体变更信号，统一刷新视图
    connect(m_model, &MediaLibrary::libraryChanged,
            this,    &MediaLibraryWidget::onLibraryChanged);

    // ... existing code ...
    setAcceptDrops(true);

    // 右键菜单
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tree, &QTreeView::customContextMenuRequested,
            this,  &MediaLibraryWidget::onContextMenuRequested);

    // 双击
    connect(m_tree, &QTreeView::doubleClicked,
            this,  &MediaLibraryWidget::onDoubleClicked);

    // 监听模型变化：行插入（条目图标已在模型侧，此信号仅留作行为扩展点）
    // 【2026-11-27 移除】原先在此为子项补挂图标——图标已由 MediaLibrary::addFileCore
    // 写入 DecorationRole（模型数据），refresh() blockSignals 期间也不丢

    // 初始化所有标志位
    initAllFlag();

    // 总体布局（去除工具栏，仅放置树视图）
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    lay->addWidget(m_tree);
    setLayout(lay);
    // 通用操作（空白、组、子项都显示）
    // QMenu ctx(m_tree);
    // 初始化右键菜单操作
    initializeContextMenu();
}

/**
 * @brief 初始化树视图外观与行为（单选、隐藏表头、图标等）
 */
void MediaLibraryWidget::initializeTreeView()
{
    m_tree->setHeaderHidden(true);
    m_tree->setRootIsDecorated(true);
    m_tree->setUniformRowHeights(true);
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection); // 默认单选
    m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tree->setExpandsOnDoubleClick(false); //  ourselves handle double click
    m_tree->setAllColumnsShowFocus(true);
    m_tree->setIconSize(QSize(18, 18));

    // 顶层组的样式（图标、加粗）
    const int topCount = m_model->rowCount();
    for (int r = 0; r < topCount; ++r) {
        QStandardItem* group = m_model->item(r);
        if (!group) continue;
        // 加粗
        QFont f = group->font();
        f.setBold(true);
        group->setFont(f);
        // 图标（存在则设置）
        const int cat = group->data(MediaLibrary::CategoryRole).toInt();
        QIcon ic = categoryIcon(cat);
        if (!ic.isNull()) {
            group->setIcon(ic);
        }
        // 分组默认折叠，文件多时避免一次性展开过长列表
        m_tree->setExpanded(group->index(), false);
    }
    // 视图侧：既支持拖也支持放置（内部拖拽）
    m_tree->setDragEnabled(true);
    // m_tree->setAcceptDrops(true);
    // m_tree->viewport()->setAcceptDrops(true);
    // m_tree->setDropIndicatorShown(true);
    // m_tree->setDragDropMode(QAbstractItemView::DragDrop);
    // m_tree->setDefaultDropAction(Qt::CopyAction);
}

void MediaLibraryWidget::initializeContextMenu()
{
    // 初始化右键菜单操作（导入、删除、清空、刷新等）
    m_ctxMenu = new QMenu(m_tree);
    // 通用操作（空白、组、子项都显示）
    m_actImportFiles   = m_ctxMenu->addAction(QIcon(":/icons/icons/import.png"),tr("导入文件"));
    m_actImportFolder  = m_ctxMenu->addAction(QIcon(":/icons/icons/folder.png"),tr("导入文件夹"));
    m_actDeleteChecked = m_ctxMenu->addAction(QIcon(":/icons/icons/remove.png"),tr("删除选中"));
    m_actClear         = m_ctxMenu->addAction(QIcon(":/icons/icons/clear.png"),tr("清空"));
    m_actRefresh       = m_ctxMenu->addAction(QIcon(":/icons/icons/reload.png"),tr("刷新"));
    m_ctxMenu->addSeparator();
    // 初始与"无右键上下文"状态一致：导入/删除仅在右键对应条目时显示
    // （本组动作同时被 MainWindow 挂到停靠面板标题栏菜单，需同步控制可见性）
    m_actDeleteChecked->setVisible(false);
    connect(m_actImportFiles,  &QAction::triggered, this, &MediaLibraryWidget::importFiles);
    connect(m_actImportFolder, &QAction::triggered, this, &MediaLibraryWidget::importFolder);
    // 连接“删除选中”到当前选择删除
    connect(m_actDeleteChecked, &QAction::triggered, this, [this] {
        deleteSelectedItems();
    });
    connect(m_actClear,        &QAction::triggered, this, &MediaLibraryWidget::clearLibrary);
    connect(m_actRefresh,      &QAction::triggered, this, [this] {
        MediaLibrary::instance()->refresh();
    });

    // 动态操作（展开/折叠、在资源管理器中显示）
    m_actToggle = m_ctxMenu->addAction(QIcon(":/icons/icons/expand.png"), tr("展开/折叠"));
    m_actToggle->setVisible(false);
    connect(m_actToggle, &QAction::triggered, this, [this] {
        if (m_contextIndex.isValid()) {
            m_tree->setExpanded(m_contextIndex, !m_tree->isExpanded(m_contextIndex));
        }
    });

    m_actReveal = m_ctxMenu->addAction(QIcon(":/icons/icons/explore.png"), tr("在资源管理器中显示"));
    m_actReveal->setVisible(false);
    connect(m_actReveal, &QAction::triggered, this, [this] {
        if (m_contextIndex.isValid()) {
            QString path = m_model->filePathForIndex(m_contextIndex);
            if (!path.isEmpty()) {
                // 【幽灵 socket 修复 2026-11-13】explorer 常驻桌面进程——
                // startDetached 句柄继承会把本进程 socket 句柄复制给
                // explorer 并长期存活（Flow 退出后端口仍被幽灵句柄占据）。
                // 统一走 bInheritHandles=FALSE 派生。
                // 【2026-11-25 修】spawnNoInherit 的 exe 实参走 CreateProcessW
                // 的 lpApplicationName——部分名只按「当前盘+当前目录」补全、
                // 不搜 PATH/Windows 目录（MSDN），传 "explorer.exe" 必然
                // ERROR_FILE_NOT_FOUND（err=2）→ 右键「在资源管理器中显示」
                // 静默无效（实证：临时探针 ok=0 err=2；改绝对路径 ok=1 且
                // 资源管理器正常弹出选中）。显式解析 %SystemRoot% 绝对路径。
                const QString windir = qEnvironmentVariable("SystemRoot");
                const QString explorer =
                    QDir(windir.isEmpty() ? QStringLiteral("C:/Windows") : windir)
                        .absoluteFilePath(QStringLiteral("explorer.exe"));
                const QString rawArgs = QStringLiteral("/select,\"%1\"")
                                            .arg(QDir::toNativeSeparators(path));
                if (!ms::spawnNoInherit(explorer, rawArgs)) {
                    // 派生失败如实留痕（qDebug → 终端显示/日志，用户定案通道）
                    qDebug() << "ms-library: show-in-explorer failed (spawn):"
                             << path;
                }
            }
        }
    });
}

/**
 * @brief 初始化所有项的“勾选”状态（已彻底废弃：不再使用复选框）
 * 【2026-11-27 清理】原残留实现在子项 flags 上设 ItemIsUserCheckable（与
 * "不再使用复选框"的注释矛盾），且为子项补挂图标（图标已模型侧自带）。
 * 现为空实现，仅保留调用点兼容。
 */
void MediaLibraryWidget::initAllFlag()
{
}

/**
 * @brief 为指定组的子项设置标志位（已彻底废弃：不再使用复选框）
 */
void MediaLibraryWidget::setChildrenFlag(QStandardItem* groupItem)
{
    Q_UNUSED(groupItem);
}

/**
 * @brief 类别的中文显示名（仅用于导入对话框过滤器，与树分组名解耦）
 */
namespace {
QString categoryDisplayLabel(MediaLibrary::Category cat)
{
    switch (cat) {
    case MediaLibrary::Category::Video:     return QObject::tr("视频");
    case MediaLibrary::Category::StandardVideo: return QObject::tr("标准视频");
    case MediaLibrary::Category::Audio:     return QObject::tr("音频");
    case MediaLibrary::Category::DMX:       return QStringLiteral("DMX");
    case MediaLibrary::Category::Image:     return QObject::tr("图片");
    case MediaLibrary::Category::Model:     return QObject::tr("3D 模型");
    case MediaLibrary::Category::Document:  return QObject::tr("文档");
    case MediaLibrary::Category::Vioso:     return QStringLiteral("Vioso");
    case MediaLibrary::Category::ISF:       return QStringLiteral("ISF");
    case MediaLibrary::Category::ChildFlow: return QObject::tr("子流程");
    case MediaLibrary::Category::Mpcdi:     return QStringLiteral("MPCDI");
    case MediaLibrary::Category::Fixture:   return QStringLiteral("Fixture/GDTF");
    case MediaLibrary::Category::Game:      return QObject::tr("游戏 ROM");
    case MediaLibrary::Category::Gesture:   return QObject::tr("手势库");
    case MediaLibrary::Category::Faust:     return QStringLiteral("Faust DSP");
    case MediaLibrary::Category::Unknown:   break;
    }
    return {};
}
} // namespace

/**
 * @brief 生成指定类别的文件对话框过滤器串；无扩展名的类别（Unknown）返回空串
 */
QString MediaLibraryWidget::categoryDialogFilter(MediaLibrary::Category cat) const
{
    const QStringList exts = MediaLibrary::categoryExtensions(cat);
    if (exts.isEmpty()) return {};
    QStringList patterns;
    for (const QString& e : exts) {
        patterns << QStringLiteral("*.") + e;
    }
    return QStringLiteral("%1 (%2)").arg(categoryDisplayLabel(cat),
                                         patterns.join(QLatin1Char(' ')));
}

/**
 * @brief 导入转码决策：候选文件含"需转码视频"时按 Settings.ini 默认得出转码意图。
 *        ask（默认）= 弹窗选择一次（可记住默认）；original/hap5 = 直接采用。
 *        ffmpeg 未找到时强制原格式并留痕，导入不中断。取消返回 false。
 *        .fap 已是转码产物（私有格式，底层 maybeTranscode 亦直接跳过），不计入需转码视频：
 *        纯 FAP 导入不弹窗，混合导入时弹窗数量也不含 FAP（图片/音频同理不打扰）
 */
bool MediaLibraryWidget::resolveImportTranscode(MediaLibrary::TranscodeIntent& intent,
                                                const QStringList& candidateFiles)
{
    intent = MediaLibrary::TranscodeIntent::FollowSettings;

    // 视频检测：用"标准视频"查询类别（Video 去掉 .fap）。
    // .fap 是转码产物/私有格式，ffprobe/ffmpeg 打不开、底层 maybeTranscode 亦直接跳过，
    // 因此纯 FAP 导入不弹窗；混合导入时弹窗计数也只统计真正需要转码的标准视频。
    static const QSet<QString> kVideoExts =
        [] {
            QSet<QString> s;
            for (const QString& e : MediaLibrary::categoryExtensions(MediaLibrary::Category::StandardVideo))
                s.insert(e);
            return s;
        }();
    const auto needsDecision = [](const QString& p) {
        return kVideoExts.contains(QFileInfo(p).suffix().toLower());
    };
    const bool hasVideo = std::any_of(candidateFiles.cbegin(), candidateFiles.cend(),
                                      needsDecision);
    if (!hasVideo) return true; // 无需转码决策（图片/音频/纯 FAP）：不打扰

    const bool ffmpegOk = !VideoTranscoder::ffmpegExecutable().isEmpty();
    const QString mode = ConfigManager::instance().getImportTranscodeMode();

    if (mode == QLatin1String("original")) {
        intent = MediaLibrary::TranscodeIntent::KeepOriginal;
        return true;
    }
    if (mode == QLatin1String("hap5") && ffmpegOk) {
        intent = MediaLibrary::TranscodeIntent::ForceHap5;
        return true;
    }
    if (mode == QLatin1String("fap") && ffmpegOk) {
        intent = MediaLibrary::TranscodeIntent::ForceFap;
        return true;
    }
    if ((mode == QLatin1String("hap5") || mode == QLatin1String("fap")) && !ffmpegOk) {
        // 设置了转码但 ffmpeg 缺失：留痕后原格式导入（不中断）
        qWarning() << "ms-library: import transcode skipped (ffmpeg.exe not found), importing as-is";
        intent = MediaLibrary::TranscodeIntent::KeepOriginal;
        return true;
    }

    // ask：弹窗选择
    const int videoCount = int(std::count_if(candidateFiles.cbegin(), candidateFiles.cend(),
                                             needsDecision));
    const HapImportChoiceDialog::Result res =
        HapImportChoiceDialog::ask(this, videoCount, ffmpegOk);
    if (res.decision == HapImportChoiceDialog::Decision::Cancel) return false;

    if (res.remember) {
        QString mode2save = QStringLiteral("original");
        if (res.decision == HapImportChoiceDialog::Decision::ForceHap5)
            mode2save = QStringLiteral("hap5");
        else if (res.decision == HapImportChoiceDialog::Decision::ForceFap)
            mode2save = QStringLiteral("fap");
        ConfigManager::instance().setImportTranscodeMode(mode2save);
    }
    switch (res.decision) {
    case HapImportChoiceDialog::Decision::ForceHap5:
        intent = MediaLibrary::TranscodeIntent::ForceHap5;
        break;
    case HapImportChoiceDialog::Decision::ForceFap:
        intent = MediaLibrary::TranscodeIntent::ForceFap;
        break;
    default:
        intent = MediaLibrary::TranscodeIntent::KeepOriginal;
        break;
    }
    return true;
}

/**
 * @brief 导入多个文件（打开文件对话框）。
 *        若右键选中了某分组/子项，则把该分组的过滤器置顶作为默认选中项（分组指定导入）；
 *        选中文件批量入库，仍由 MediaLibrary::detectCategory 按扩展名自动归类；
 *        含视频文件时先走导入转码决策（弹窗/默认），取消则中止
 */
void MediaLibraryWidget::importFiles()
{
    // 全部支持格式与各分类过滤器；扩展名与 MediaLibrary::categoryExtensions 同源
    static const QString allFilter = tr(
        "全部支持格式 ("
        "*.mp4 *.mov *.mkv *.avi *.wmv *.flv *.webm "
        "*.wav *.mp3 *.flac *.aac *.ogg *.m4a "
        "*.jpg *.jpeg *.png *.bmp *.gif *.webp *.tif *.tiff "
        "*.dmx "
        "*.obj *.fbx *.stl *.gltf *.glb "
        "*.txt *.json *.xml *.cfg *.log *.md *.csv *.ini "
        "*.vwf *.fs *.childflow *.mpcdi *.gdtf "
        "*.gba *.gb *.gbc *.dsp"
        ");;"
        "视频 (*.mp4 *.mov *.mkv *.avi *.wmv *.flv *.webm);;"
        "音频 (*.wav *.mp3 *.flac *.aac *.ogg *.m4a);;"
        "图片 (*.jpg *.jpeg *.png *.bmp *.gif *.webp *.tif *.tiff);;"
        "DMX (*.dmx);;"
        "3D 模型 (*.obj *.fbx *.stl *.gltf *.glb);;"
        "文档 (*.txt *.json *.xml *.cfg *.log *.md *.csv *.ini);;"
        "Vioso (*.vwf);;"
        "MPCDI (*.mpcdi);;"
        "ISF (*.fs);;"
        "Child Flow (*.childflow);;"
        "Fixture/GDTF (*.gdtf);;"
        "游戏 ROM (*.gba *.gb *.gbc);;"
        "Faust DSP (*.dsp);;"
        "所有文件 (*.*)");

    // 分组指定导入：该分组过滤器置顶，对话框默认选中它
    QString filter = allFilter;
    const QString catFilter = categoryDialogFilter(m_contextCategory);
    if (!catFilter.isEmpty()) {
        filter = catFilter + QStringLiteral(";;") + allFilter;
    }

    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("导入媒体文件"), QString(), filter);
    if (files.isEmpty()) return;
    // 含视频时先决策导入转码方式（弹窗/记住的默认）；取消则中止导入
    MediaLibrary::TranscodeIntent intent;
    if (!resolveImportTranscode(intent, files)) return;
    m_model->addFiles(files, intent);
}

/**
 * @brief 导入文件夹（仅添加该文件夹下的一层文件）。
 *        若右键选中了某分组/子项，则仅导入该分组扩展名匹配的文件（分组指定导入）
 */
void MediaLibraryWidget::importFolder()
{
    // 函数级注释：选择文件夹并将该目录下一层文件加入模型；分组上下文下按分组扩展名过滤
    const QString dir = QFileDialog::getExistingDirectory(this, tr("选择文件夹"));
    if (dir.isEmpty()) return;

    const QStringList exts = MediaLibrary::categoryExtensions(m_contextCategory);
    if (exts.isEmpty()) {
        // 无分组上下文或 Unknown：保持旧行为，导入全部文件
        const QDir d0(dir);
        QStringList all;
        for (const QFileInfo& fi : d0.entryInfoList(QDir::Files | QDir::NoDotAndDotDot))
            all << fi.absoluteFilePath();
        // 含视频时先决策导入转码方式；取消则中止
        MediaLibrary::TranscodeIntent intent;
        if (!resolveImportTranscode(intent, all)) return;
        m_model->addFiles(all, intent);
        return;
    }

    const QDir d(dir);
    const QFileInfoList infos = d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    QStringList matched;
    matched.reserve(infos.size());
    for (const QFileInfo& fi : infos) {
        if (exts.contains(fi.suffix().toLower())) {
            matched << fi.absoluteFilePath();
        }
    }
    if (!matched.isEmpty()) {
        // 分组上下文（含视频组）同样走转码决策；取消则中止
        MediaLibrary::TranscodeIntent intent;
        if (!resolveImportTranscode(intent, matched)) return;
        m_model->addFiles(matched, intent);
    }
}

/**
 * @brief 删除当前条目；删除完成后清空选择高亮。
 *        优先使用右键所在条目（删除菜单仅对文件子项显示），无右键上下文时
 *        回退到树视图当前选中项，兼容外部动作触发。
 */
void MediaLibraryWidget::deleteSelectedItems()
{
    // 函数级注释：优先取右键上下文条目，否则取树视图当前选择；仅对子项执行删除
    QModelIndex idx = m_contextIndex;
    if (!idx.isValid()) {
        QItemSelectionModel* sel = m_tree->selectionModel();
        if (!sel) return;
        idx = sel->currentIndex();
    }
    if (!idx.isValid()) return;

    // 顶层组不删除，仅对子项（有文件路径）进行删除
    const QString path = m_model->filePathForIndex(idx);
    if (path.isEmpty()) {
        // 若选中的是组节点则不处理
        return;
    }

    // 执行删除
    m_model->removeIndexes(QList<QModelIndex>() << idx);

    // 清空当前选择项，避免删除后仍保留高亮
    m_tree->clearSelection();
}

/**
 * @brief 清空媒体库（保留分组）
 */
void MediaLibraryWidget::clearLibrary()
{
    // 函数级注释：清空媒体库会同步删除存储目录中的文件，必须先弹窗确认
    const QMessageBox::StandardButton ret = QMessageBox::question(
        this,
        tr("清空媒体库"),
        tr("确定要清空媒体库吗？\n\n存储目录中的媒体文件将被一并删除，此操作不可撤销。"),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ret != QMessageBox::Yes) {
        return;
    }
    // 调用模型清空，同时重置所有复选框
    m_model->clearLibrary();
    // initCheckableForAll();
}

/**
 * @brief 处理双击：子项打开文件；组节点切换展开
 */
void MediaLibraryWidget::onDoubleClicked(const QModelIndex& index)
{
    if (!index.isValid()) return;
    // 组节点：切换展开
    const QString path = m_model->filePathForIndex(index);
    if (path.isEmpty()) {
        const bool isExp = m_tree->isExpanded(index);
        m_tree->setExpanded(index, !isExp);
        return;
    }
    // 子项：打开文件 + 发信号
    emit fileActivated(path);
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

/**
 * @brief 右键菜单请求：在光标处弹出菜单（空白、组、子项均支持）
 */

void MediaLibraryWidget::onContextMenuRequested(const QPoint& pos)
{
    m_contextIndex = m_tree->indexAt(pos);
    const QString path = m_contextIndex.isValid() ? m_model->filePathForIndex(m_contextIndex) : QString();

    // Reset visibility
    m_actToggle->setVisible(false);
    m_actReveal->setVisible(false);
    m_actDeleteChecked->setVisible(false);

    // 分组指定导入：导入动作仅对有效条目（分组或其子项）显示，空白处隐藏；
    // 并记录该条目所属类别，供导入对话框过滤器使用
    const bool hasContextItem = m_contextIndex.isValid();
    m_actImportFiles->setVisible(hasContextItem);
    m_actImportFolder->setVisible(hasContextItem);
    m_contextCategory = hasContextItem
        ? static_cast<MediaLibrary::Category>(m_contextIndex.data(MediaLibrary::CategoryRole).toInt())
        : MediaLibrary::Category::Unknown;

    if (m_contextIndex.isValid()) {
        if (path.isEmpty()) {
            // Group node: show toggle
            m_actToggle->setVisible(true);
        } else {
            // Item node: show reveal + delete（删除仅作用于文件条目）
            m_actReveal->setVisible(true);
            m_actDeleteChecked->setVisible(true);
        }
    }

    m_ctxMenu->exec(m_tree->viewport()->mapToGlobal(pos));
}

/**
 * @brief 根据类别值返回组图标（转发模型侧统一源，消双份 switch 维护）
 */
QIcon MediaLibraryWidget::categoryIcon(int cat) const
{
    return MediaLibrary::categoryIcon(cat);
}

/**
 * @brief 事件过滤器：接收 Windows 资源管理器拖拽到 TreeView 空白区域
 * - DragEnter / DragMove：若包含 URL 则接受提出的动作
 * - Drop：解析 URL，为文件调用 addFiles；为文件夹调用 addFolder
 */
void MediaLibraryWidget::dragEnterEvent(QDragEnterEvent* event)
{
    // 函数级注释：当拖拽进入控件区域，如果包含本地文件/文件夹 URL，则接受拖拽（复制动作）
    const QMimeData* md = event ? event->mimeData() : nullptr;
    if (md && md->hasUrls()) {
        event->acceptProposedAction();
    } else {
        QWidget::dragEnterEvent(event);
    }
}

void MediaLibraryWidget::dragMoveEvent(QDragMoveEvent* event)
{
    // 函数级注释：拖拽在控件内移动，若为本地 URL 则保持接受状态，显示放置指示
    const QMimeData* md = event ? event->mimeData() : nullptr;
    if (md && md->hasUrls()) {
        event->acceptProposedAction();
    } else {
        QWidget::dragMoveEvent(event);
    }
}

void MediaLibraryWidget::dropEvent(QDropEvent* event)
{
    // 函数级注释：放置时解析所有 URL；文件批量导入，文件夹逐个导入。
    // 含视频文件（含拖入文件夹一层内的视频）时先走导入转码决策，取消则中止
    const QMimeData* md = event ? event->mimeData() : nullptr;
    if (!md || !md->hasUrls()) {
        QWidget::dropEvent(event);
        return;
    }

    QStringList files;
    QStringList folders;

    for (const QUrl& u : md->urls()) {
        if (!u.isLocalFile()) continue;
        const QString p = u.toLocalFile();
        if (p.isEmpty()) continue;
        QFileInfo fi(p);
        if (fi.isDir()) folders << p;
        else if (fi.isFile()) files << p;
    }

    // 决策候选 = 直接拖入的文件 + 拖入文件夹一层内的全部文件
    // （addFolder 仅扫一层，与决策覆盖范围一致）
    QStringList candidates = files;
    for (const QString& dir : folders) {
        const QDir d(dir);
        for (const QFileInfo& fi : d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot))
            candidates << fi.absoluteFilePath();
    }
    MediaLibrary::TranscodeIntent intent;
    if (!resolveImportTranscode(intent, candidates)) {
        event->acceptProposedAction(); // 用户取消：吞掉本次拖放，不入库
        return;
    }

    if (!files.isEmpty()) m_model->addFiles(files, intent);
    for (const QString& dir : folders) m_model->addFolder(dir, intent);

    event->acceptProposedAction();
}

void MediaLibraryWidget::onLibraryChanged()
{
    // 函数级注释：
    // 1) refresh() 过程中屏蔽了模型信号，视图未收到 rowsInserted/rowsRemoved，
    //    因此此处重绑模型以对齐显示；
    // 2) 【2026-11-27】重绑前记录展开状态（按类别）与当前条目（按路径），
    //    重绑后恢复——原先 initializeTreeView 的"全部默认折叠"导致任何变更
    //    （导入/网页上传/转码完成/手动刷新）都会把用户展开的分组合上；
    // 3) 组图标/加粗是 QStandardItem 持久数据，重绑不丢，无需重设；
    //    子项图标已在模型侧（MediaLibrary::addFileCore 写 DecorationRole）。

    // 记录展开状态与当前条目路径
    QSet<int> expandedCats;
    for (int r = 0; r < m_model->rowCount(); ++r) {
        const QStandardItem* group = m_model->item(r);
        if (group && m_tree->isExpanded(group->index())) {
            expandedCats.insert(group->data(MediaLibrary::CategoryRole).toInt());
        }
    }
    const QString curPath = m_model->filePathForIndex(m_tree->currentIndex());

    // 强制刷新绑定，确保视图重新构建
    m_tree->setModel(nullptr);
    m_tree->setModel(m_model);

    // 恢复展开状态
    for (int r = 0; r < m_model->rowCount(); ++r) {
        const QStandardItem* group = m_model->item(r);
        if (!group) continue;
        if (expandedCats.contains(group->data(MediaLibrary::CategoryRole).toInt())) {
            m_tree->setExpanded(group->index(), true);
        }
    }

    // 恢复当前条目（按路径查回；裸 QModelIndex 跨重绑不可靠，路径最稳）
    if (!curPath.isEmpty()) {
        bool restored = false;
        for (int r = 0; r < m_model->rowCount() && !restored; ++r) {
            const QStandardItem* group = m_model->item(r);
            if (!group) continue;
            for (int i = 0; i < group->rowCount(); ++i) {
                const QStandardItem* child = group->child(i);
                if (child && m_model->filePathForIndex(child->index()) == curPath) {
                    m_tree->setCurrentIndex(child->index());
                    restored = true;
                    break;
                }
            }
        }
    }

    // 右键上下文索引跨重绑失效，置空（下次右键重新赋值）
    m_contextIndex = QModelIndex();
}