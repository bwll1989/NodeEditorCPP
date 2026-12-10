//
// Created by WuBin on 2025/11/1.
//

#include "TimeLineNodeToolBar.h"
#include "TimelineEngine.h"
#include <QStyle>
#include <QApplication>
#include <QClipboard>

TimeLineNodeToolBar::TimeLineNodeToolBar(QWidget* parent)
    : BaseTimelineToolbar(parent)
{
    createActions();
    setupUI();
}

TimeLineNodeToolBar::~TimeLineNodeToolBar()
{
}

QString TimeLineNodeToolBar::makeBusAddress(const QString& relative) const
{
    // 与 NodeDelegateModel::makeFullOscAddress 对齐：
    // 根层 parentAlias 为空 → /dataflow/<nodeId><relative>
    // 嵌套 → /dataflow/<parentAlias>/<nodeId><relative>
    const QString norm = relative.startsWith('/') ? relative : ("/" + relative);
    const QString parent = m_parentAlias.trimmed();
    if (parent.isEmpty()) {
        return QStringLiteral("/dataflow/%1%2").arg(m_nodeId).arg(norm);
    }
    return QStringLiteral("/dataflow/%1/%2%3").arg(parent).arg(m_nodeId).arg(norm);
}

void TimeLineNodeToolBar::bindBus(const QString& parentAlias, int nodeId)
{
    if (m_busBound) {
        return;
    }
    // 根层 parentAlias 为空是合法的，仅 nodeId 无效时拒绝绑定
    if (nodeId < 0) {
        return;
    }
    m_parentAlias = parentAlias.trimmed();
    m_nodeId = nodeId;
    m_busBound = true;
}

void TimeLineNodeToolBar::createActions()
{
    // 创建播放动作
    m_playAction = new QAction(this);
    m_playAction->setIcon(QIcon(":/tlnode/icons/play.png"));
    m_playAction->setToolTip(QStringLiteral("Play"));
    m_playAction->setShortcut(QKeySequence(Qt::Key_Space));
    connect(m_playAction, &QAction::triggered, [this]() {
        m_isPlaying = !m_isPlaying;
        m_playAction->setIcon(QIcon(m_isPlaying ? ":/tlnode/icons/pause.png" : ":/tlnode/icons/play.png"));
        m_playAction->setToolTip(m_isPlaying ? QStringLiteral("Pause") : QStringLiteral("Play"));
        if (m_isPlaying) {
            emit playClicked();
        } else {
            emit pauseClicked();
        }
    });

    // 创建停止动作
    m_stopAction = new QAction(this);
    m_stopAction->setIcon(QIcon(":/tlnode/icons/stop.png"));
    m_stopAction->setToolTip(QStringLiteral("Stop"));
    connect(m_stopAction, &QAction::triggered, [this]() {
        if (m_isPlaying) {
            m_isPlaying = false;
            m_playAction->setIcon(QIcon(":/tlnode/icons/play.png"));
            m_playAction->setToolTip(QStringLiteral("Play"));
           
        }
        emit stopClicked();
    });

    // 创建循环动作
    m_loopAction = new QAction(this);
    m_loopAction->setIcon(QIcon(":/tlnode/icons/repeat.png"));
    m_loopAction->setToolTip(QStringLiteral("Loop"));
    m_loopAction->setCheckable(true);
    connect(m_loopAction, &QAction::toggled, [this](bool enabled) {
        emit loopToggled(enabled);
    });

    m_nextFrameAction = new QAction(this);
    m_nextFrameAction->setIcon(QIcon(":/tlnode/icons/rewind-forward.png"));
    m_nextFrameAction->setToolTip(QStringLiteral("Next Frame"));
    m_nextFrameAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Right));
    connect(m_nextFrameAction, &QAction::triggered, this, &TimeLineNodeToolBar::nextFrameClicked);

    m_previousFrameAction = new QAction(this);

    m_previousFrameAction->setIcon(QIcon(":/tlnode/icons/rewind-back.png"));
    m_previousFrameAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Left));
    m_previousFrameAction->setToolTip(QStringLiteral("Previous Frame"));
    connect(m_previousFrameAction, &QAction::triggered, this, &TimeLineNodeToolBar::prevFrameClicked);

    m_nextMediaAction = new QAction(this);
    m_nextMediaAction->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Right));
    m_nextMediaAction->setIcon(QIcon(":/tlnode/icons/play-next.png"));
    m_nextMediaAction->setToolTip(QStringLiteral("Next Media"));
    // connect(m_nextMediaAction, &QAction::triggered, this, &TimeLineNodeToolBar::nextMediaClicked);

    m_previousMediaAction = new QAction(this);
    m_previousMediaAction->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Left));
    m_previousMediaAction->setIcon(QIcon(":/tlnode/icons/play-previous.png"));
    m_previousMediaAction->setToolTip(QStringLiteral("Previous Media"));
    // connect(m_previousMediaAction, &QAction::triggered, this, &TimeLineNodeToolBar::previousMediaClicked);

    // m_fullscreenAction = new QAction(this);
    // m_fullscreenAction->setIcon(QIcon(":/tlnode/icons/fullscreen-enter.png"));
    // m_fullscreenAction->setToolTip(tr("Fullscreen"));
    // // connect(m_fullscreenAction, &QAction::triggered, this, &TimeLineNodeToolBar::fullscreenClicked);
    //
    // m_settingsAction = new QAction(this);
    // m_settingsAction->setIcon(QIcon(":/tlnode/icons/settings.png"));
    // m_settingsAction->setToolTip(tr("Settings"));
    // connect(m_settingsAction, &QAction::triggered, this, [this]() {
    //     emit settingsClicked();
    // });

    // m_outputAction = new QAction(this);
    // m_outputAction->setIcon(QIcon(":/tlnode/icons/views.png"));
    // m_outputAction->setToolTip(tr("Output Window"));
    // m_outputAction->setCheckable(true);
    // connect(m_outputAction, &QAction::toggled, this, &TimeLineNodeToolBar::outputWindowToggled);

    m_moveClipLeftAction = new QAction(this);
//    m_moveClipLeftAction->setShortcut(QKeySequence(Qt::Key_Left));
    m_moveClipLeftAction->setIcon(QIcon(":/tlnode/icons/move-left.png"));
    m_moveClipLeftAction->setToolTip(QStringLiteral("Move clip -1 frame"));
    connect(m_moveClipLeftAction, &QAction::triggered, this,[this]() {
       emit moveClipClicked(-1);
    });

    m_moveClipRightAction = new QAction(this);
//    m_moveClipRightAction->setShortcut(QKeySequence(Qt::Key_Right));
    m_moveClipRightAction->setIcon(QIcon(":/tlnode/icons/move-right.png"));
    m_moveClipRightAction->setToolTip(QStringLiteral("Move clip +1 frame"));
    connect(m_moveClipRightAction, &QAction::triggered, this,[this]() {
       emit moveClipClicked(1);
    });
    // 删除
    m_deleteClipAction = new QAction(this);
//    m_deleteClipAction->setShortcut(QKeySequence(Qt::Key_Delete));
    m_deleteClipAction->setIcon(QIcon(":/tlnode/icons/delete-clip.png"));
    m_deleteClipAction->setToolTip(QStringLiteral("Delete Clip"));
    connect(m_deleteClipAction, &QAction::triggered, this, &TimeLineNodeToolBar::deleteClipClicked);
    // 创建缩放动作
    m_zoomInAction = new QAction(this);
    m_zoomInAction->setIcon(QIcon(":/tlnode/icons/zoomin.png"));
    m_zoomInAction->setToolTip(QStringLiteral("Zoom In"));
    connect(m_zoomInAction, &QAction::triggered, this, &TimeLineNodeToolBar::zoomInClicked);

    m_zoomOutAction = new QAction(this);
    m_zoomOutAction->setIcon(QIcon(":/tlnode/icons/zoomout.png"));
    m_zoomOutAction->setToolTip(QStringLiteral("Zoom Out"));
    connect(m_zoomOutAction, &QAction::triggered, this, &TimeLineNodeToolBar::zoomOutClicked);

}

void TimeLineNodeToolBar::setupUI()
{
    // 添加动作到工具栏
    addAction(m_previousMediaAction);
    m_allActions["previousMedia"]=m_previousMediaAction;
    addAction(m_previousFrameAction);
    m_allActions["previousFrame"]=m_previousFrameAction;
    addAction(m_playAction);
    m_allActions["play"]=m_playAction;
    // 注册play 外部控制
    registerOSCControl("/play",m_playAction);
    addAction(m_stopAction);
    m_allActions["stop"]=m_stopAction;
    // 注册stop 外部控制
    registerOSCControl("/stop",m_stopAction);
    addAction(m_nextFrameAction);
    m_allActions["nextFrame"]=m_nextFrameAction;
    addAction(m_nextMediaAction);
    m_allActions["nextMedia"]=m_nextMediaAction;

    addAction(m_loopAction);
    m_allActions["loop"]=m_loopAction;
    // 注册loop 外部控制
    registerOSCControl("/loop",m_loopAction);
    // addAction(m_outputAction);
    // BaseTimelineToolbar::registerOSCControl("/output",m_outputAction);
    addSeparator();
    addAction(m_moveClipLeftAction);
    m_allActions["moveClipLeft"]=m_moveClipLeftAction;

    addAction(m_moveClipRightAction);
    m_allActions["moveClipRight"]=m_moveClipRightAction;

    addAction(m_deleteClipAction);
    m_allActions["deleteClip"]=m_deleteClipAction;

    addAction(m_zoomInAction);
    m_allActions["zoomIn"]=m_zoomInAction;
    addAction(m_zoomOutAction);
    m_allActions["zoomOut"]=m_zoomOutAction;
    // 当前帧动作
    m_currentFrameAction = new QAction(this);
    m_currentFrameAction->setIcon(QIcon(":/tlnode/icons/cursor.png"));
    m_currentFrameAction->setToolTip(QStringLiteral("Current Frame"));
    addAction(m_currentFrameAction);
    m_allActions["currentFrame"]=m_currentFrameAction;
    // 注册currentFrame 外部控制
    registerOSCControl("/currentFrame",m_currentFrameAction);
    // 设置工具栏样式
    setMovable(false);
    setIconSize(QSize(toolbarButtonWidth, toolbarButtonWidth));
}

void TimeLineNodeToolBar::setPlaybackState(bool isPlaying)
{
    if (m_isPlaying == isPlaying) {
        return;
    }
    m_isPlaying = isPlaying;
    m_playAction->setIcon(QIcon(m_isPlaying ? ":/tlnode/icons/pause.png" : ":/tlnode/icons/play.png"));
    m_playAction->setToolTip(m_isPlaying ? QStringLiteral("Pause") : QStringLiteral("Play"));

}

void TimeLineNodeToolBar::setLoopState(bool isLooping)
{
    if (m_loopAction->isChecked() == isLooping) {
        return;
    }

    m_loopAction->blockSignals(true);
    m_loopAction->setChecked(isLooping);
    m_loopAction->blockSignals(false);
    m_loopAction->setToolTip(isLooping ? QStringLiteral("Loop Off") : QStringLiteral("Loop"));
}


std::unordered_map<QString, QAction *> TimeLineNodeToolBar::allActions() {
    return m_allActions;
}

void TimeLineNodeToolBar::startDrag(QAction* widget)
{
    // 找到对应的OSC地址
    QString oscAddress;
    for (const auto& pair : *_OscMapping) {
        if (pair.second == widget) {
            oscAddress = pair.first;
            break;
        }
    }

    if (oscAddress.isEmpty()) return;

    OSCMessage message;
    message.address = makeBusAddress(oscAddress);
    message.host = "127.0.0.1";
    message.port = 8991;
    QClipboard* clipboard = QApplication::clipboard();
    clipboard->setText(message.address);
    // 获取控件的值

    message.value = widget->isChecked();
    message.type = "Int";


    QByteArray itemData;
    QDataStream dataStream(&itemData, QIODevice::WriteOnly);
    dataStream << message.host << message.port << message.address << message.value<<message.type;

    QMimeData* mimeData = new QMimeData;
    mimeData->setData("application/x-osc-address", itemData);

    QDrag* drag = new QDrag(widget);
    drag->setMimeData(mimeData);
    QPixmap pixmap(200, 30);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);

    // 绘制背景
    QColor bgColor(40, 40, 40, 200);  // 半透明深灰色
    painter.setBrush(bgColor);
    painter.setPen(Qt::NoPen);
    painter.drawRoundedRect(pixmap.rect(), 5, 5);  // 圆角矩形
    // 绘制文本
    painter.setPen(Qt::white);
    QFont font = painter.font();
    font.setPointSize(9);
    painter.setFont(font);
    QRect textRect = pixmap.rect().adjusted(30, 0, -8, 0);  // 图标右侧的文本区域
    painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, message.address);

    // 设置拖拽预览
    drag->setPixmap(pixmap);
    drag->setHotSpot(QPoint(pixmap.width()/2, pixmap.height()/2));  // 热点在中心

    drag->exec(Qt::CopyAction);
}
