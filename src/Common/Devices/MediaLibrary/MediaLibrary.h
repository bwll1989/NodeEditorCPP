#pragma once
#include <QObject>
#include <functional>
// #include <QStandardItemModel>
#include <QJsonObject>
#include <QJsonArray>
#include <QFileInfo>
#include <QDir>
#include <QStandardPaths>
#include <QtGui/QStandardItemModel>

// 守卫：VideoTranscoder.h 定义同一宏，同 TU 同时包含两个头时避免 C4005 重定义
#ifndef MEDIAMANGER_EXPORT
#ifdef MEDIAMANGER_LIBRARY
#define MEDIAMANGER_EXPORT Q_DECL_EXPORT
#else
#define MEDIAMANGER_EXPORT Q_DECL_IMPORT
#endif
#endif

/**
 * @class MediaLibrary
 * @brief 媒体库数据模型。负责分类、增删、去重、序号维护以及JSON持久化。
 */
class MEDIAMANGER_EXPORT MediaLibrary : public QStandardItemModel
{
    Q_OBJECT
public:
    /**
     * @brief 媒体类别
     */
    enum class Category {
        Video,
        Audio,
        DMX,
        Image,
        Model,
        Document,
        Vioso,
        ISF,
        ChildFlow,
        Mpcdi,
        Fixture,
        Game,
        Gesture,
        Faust,
        Unknown,
        /**
         * 查询用虚拟类别：标准视频 = Video 去掉 .fap（转码产物，标准解码器打不开）。
         * 刻意排在末尾——不改变既有枚举值（跨 DLL CategoryRole int 兼容）。
         * 不建顶层组、不参与 detectCategory 入库/JSON 持久化/拖拽 mime；
         * 仅供 getFileList()/categoryExtensions() 显式查询（VideoDecoder 候选框、导入转码决策）。
         */
        StandardVideo
    };
    Q_ENUM(Category)

    /**
     * @brief 导入转码决策（2026-12-02 导入转码选项 feature）
     * FollowSettings 按 Settings.ini General/ImportTranscodeMode 处理
     * （ask/original→不转；hap5/fap→转码）；KeepOriginal 绝不转码；
     * ForceHap5/ForceFap 强制转码（UI 弹窗用户选择后传入）。
     * 两者转码动作相同（ffmpeg→Hap5 MOV），差异在产物入库：ForceFap
     * 经 setTranscodeOutFilter 安装的 remux 钩子把 MOV 封装为 .fap。
     */
    enum class TranscodeIntent {
        FollowSettings,
        KeepOriginal,
        ForceHap5,
        ForceFap,
    };
    Q_ENUM(TranscodeIntent)

    /**
     * @brief 转码产物入库过滤钩子（2026-12-02 .fap 专用格式）。
     *        由宿主层（主程序，持有 MediaCore remux 能力）安装——MediaManger
     *        只链 Qt/AppConfig，不能在此 remux。transcodeFinished 成功且产物
     *        非空时调用 f(src, out)，返回实际入库路径（如 .mov→.fap）；
     *        返回原 out（或空串）表示不替换/回退原产物。实现用 cpp 内
     *        局部 static 存储——不改 MediaLibrary 对象布局（跨 DLL 单例布局铁律）。
     */
    using TranscodeOutFilter = std::function<QString(const QString& src, const QString& out)>;
    static void setTranscodeOutFilter(TranscodeOutFilter f);
    static const TranscodeOutFilter& transcodeOutFilter();

    /**
     * @brief FAP 意图按文件精确标记/消费（2026-12-03）。
     *        maybeTranscode(ForceFap) 时 mark；转码产物入库过滤钩子以 consume
     *        判定是否 remux——UI 弹窗与网页上传（handleExternalImport）同源，
     *        不再依赖 widget 层批次级全局开关。转码严格串行且信号在主线程，
     *        cpp 内局部 static QSet 无需加锁；失败路径 consume 丢弃防残留。
     */
    static void markFapIntent(const QString& src);
    static bool consumeFapIntent(const QString& src);

    /**
     * @brief 自定义数据角色
     * PathRole     文件绝对路径
     * CategoryRole 文件所属类别
     * OrdinalRole  序号（在类别中的位置，从1开始）
     */
    enum Roles {
        PathRole     = Qt::UserRole + 1,
        CategoryRole = Qt::UserRole + 2,
        OrdinalRole  = Qt::UserRole + 3,
        ParentRowRole= Qt::UserRole + 4,  // 父组的行号（顶层组为 -1）
        ProgressRole = Qt::UserRole + 5   // 进度百分比 0-100（-1/无效=无进度；导入复制与视频转码共用）
    };

    /**
     * @brief 构造函数：初始化五个分类的组节点
     */
    explicit MediaLibrary(QObject* parent = nullptr);

    static MediaLibrary* instance() {
        static MediaLibrary* sender = nullptr;
        if (!sender) {
            sender = new MediaLibrary();
        }
        return sender;
    }
    /**
     * @brief 确保类别根项存在并返回
     */
    QStandardItem* ensureCategory(Category cat);

    /**
     * @brief 根据文件路径添加单个文件，自动分类、去重并维护序号
     * @return 新增的索引；若重复则返回无效索引
     */
    QModelIndex addFile(const QString& absPath);

    /**
     * @brief 批量添加文件
     * @param intent 导入转码决策（默认按设置处理；UI 弹窗后传 KeepOriginal/ForceHap5）
     */
    void addFiles(const QStringList& absPaths,
                  TranscodeIntent intent = TranscodeIntent::FollowSettings);

    /**
     * @brief 添加文件夹（递归或扁平可按需扩展，这里仅一层）
     */
    void addFolder(const QString& folderPath,
                   TranscodeIntent intent = TranscodeIntent::FollowSettings);

    /**
     * @brief 删除选中索引（支持多选），自动重排序号
     */
    void removeIndexes(const QModelIndexList& indexes);

    /**
     * @brief 清空媒体库（保留分类组节点）
     */
    void clearLibrary();

    /**
     * @brief 外部通道（网页上传等）文件落盘后的统一处理：刷新模型入库，并按 intent 对视频触发转码
     *        供 HttpServer 线程经 QMetaObject::invokeMethod(QueuedConnection) 调用，实际在主线程执行
     * @param intent 转码意图：0=FollowSettings（按设置，ask=不转）1=KeepOriginal 2=ForceHap5 3=ForceFap
     *        （跨线程 invokeMethod 走 int——TranscodeIntent 枚举已 Q_ENUM，此处保持 int 签名简单）
     */
    Q_INVOKABLE void handleExternalImport(const QString& absPath, int intent = 0);

    /**
     * @brief 返回某索引对应的文件路径（若为组节点则返回空）
     */
    QString filePathForIndex(const QModelIndex& index) const;

    /**
     * @brief 返回全部文件路径
     */
    QStringList allFiles() const;

    QStringList getFileList(Category cat) const;

    /**
     * @brief 返回类别对应的文件扩展名列表（不含点，全小写）
     *        作为自动分类与导入对话框过滤器的统一数据源，避免两处扩展名不同步
     */
    static QStringList categoryExtensions(Category cat);

    /**
     * @brief 类别图标（模型侧统一数据源）。
     *        addFileCore/addPendingEntry 写入条目 DecorationRole——图标作为模型数据，
     *        refresh() blockSignals 挡住 rowsInserted 时视图重绑仍能取到
     *        （原先靠视图侧 onRowsInserted 补挂，该路径被 blockSignals 挡掉即丢图标）
     */
    static QIcon categoryIcon(int cat);


    /**
     * @brief 导出为 JSON 对象
     */
    QJsonObject toJson() const;

    /**
     * @brief 从 JSON 对象加载
     */
    bool fromJson(const QJsonObject& obj);

    /**
     * @brief 保存到文件（UTF-8 JSON）
     */
    bool saveToFile(const QString& jsonPath) const;

    /**
     * @brief 从文件加载（UTF-8 JSON）
     */
    bool loadFromFile(const QString& jsonPath);

signals:
    /**
     * @brief 数据变更信号（用于通知视图层刷新或外部持久化）
     */
    void libraryChanged();
public slots:
    /**
     *
     */
    void refresh();
private:
    /**
     * @brief 根据扩展名判定类别
     */
    Category detectCategory(const QString& absPath) const;

    /**
     * @brief addFile 的静默核心（不 emit libraryChanged）。
     *        批量导入/refresh/fromJson 用它逐条插入、最后统一 emit 一次，
     *        避免视图被 libraryChanged 触发 N 次重绑
     */
    QModelIndex addFileCore(const QString& absPath);

    /**
     * @brief 类别中文名
     */
    QString categoryName(Category cat) const;

    /**
     * @brief 为指定类别组重排序号
     */
    void renumberCategory(QStandardItem* catItem);

    /**
     * @brief 判断该类别组内是否存在指定路径的文件（去重）
     */
    bool existsInCategory(QStandardItem* catItem, const QString& absPath) const;

    /**
     * @brief 全库按路径查条目（大小写不敏感）；找不到返回 nullptr
     *        供复制/转码进度回写定位条目
     */
    QStandardItem* entryForPath(const QString& absPath) const;

    /**
     * @brief 单行文本重排：序号 + 文件名 +（状态后缀）。renumberCategory 的单行版，
     *        供进度高频更新只刷新目标条目、不重排全组
     */
    void refreshEntryText(QStandardItem* item);

    /**
     * @brief 更新条目进度（ProgressRole + 状态后缀）。status 为空串则清除状态。
     *        导入复制与视频转码共用；条目不存在时静默返回
     */
    void setEntryProgress(const QString& path, int percent, const QString& status);

    /**
     * @brief 插入"导入复制中"占位条目（不做磁盘存在性检查——目标文件尚未复制完）
     *        状态挂"复制中…"，复制完成回调里清除状态/转码，失败则挂【复制失败】
     */
    void addPendingEntry(const QString& targetPath);

    /**
     * @brief 移除库内指向指定路径的全部条目（覆盖导入时清旧条目，让新条目重新编号）
     */
    void removeItemForPath(const QString& absPath);

    /**
     * @brief 后台线程块拷贝 srcPath→tmp，成功后改名为 targetPath；
     *        进度经 invokeMethod 排回主线程 setEntryProgress，完成走 finishBackgroundCopy
     */
    void startBackgroundCopy(const QString& srcPath, const QString& targetPath,
                             TranscodeIntent intent);

    /**
     * @brief 复制完成回调（恒主线程）：成功清状态+触发转码；失败删临时文件挂【复制失败】
     */
    void finishBackgroundCopy(const QString& targetPath, bool ok, const QString& err,
                              TranscodeIntent intent);

    /**
     * @brief 若为视频类文件则加入 HAP 自动转码队列（仅显式导入时调用）
     * @param intent 导入转码决策（沿 addFiles/addFolder 链透传；KeepOriginal 直接返回）
     */
    void maybeTranscode(const QString& absPath,
                        TranscodeIntent intent = TranscodeIntent::FollowSettings);
private:
    QHash<Category, QStandardItem*> m_categories;

    /**
     * @brief 视频转码状态表（key=源文件绝对路径，value=状态文案）
     *        非空时 renumberCategory 在条目文本后附加【状态】后缀
     */
    QHash<QString, QString> m_statusByPath;
    void initializeStorageDir();
    QString uniqueFileNameInStorage(const QString& fileName) const;
    // 新增：判断路径是否位于存储目录
    bool isInStorageDir(const QString& absPath) const;

    /**
     * @brief 重写角色名映射，向 QML 暴露自定义角色
     */
    QHash<int, QByteArray> roleNames() const override;
    /**
     * @brief 支持从媒体库拖拽：提供文件URL等mime类型
     * 生成 text/uri-list，便于其他视图识别并创建对应节点
     */
    QMimeData* mimeData(const QModelIndexList& indexes) const override;

    /**
     * @brief 声明模型支持的拖拽mime类型（包含 text/uri-list）
     */
    QStringList mimeTypes() const override;

    /**
     * @brief 拖拽动作为复制（不移动媒体库条目）
     */
    Qt::DropActions supportedDragActions() const override;
};