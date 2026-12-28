//
// Created by WuBin on 2026/12/28.
//
// TUIO 1.1 receiver — TuioListener -> Qt signal bridge.
// See TuioReceiver.h for the threading model and frame contract.

#include "TuioReceiver.h"
#include "TUIO/TuioClient.h"
#include "TUIO/TuioCursor.h"
#include "TUIO/TuioObject.h"
#include "TUIO/TuioBlob.h"

#include <QTimer>
#include <QVariantList>

namespace {
    /** No bundle for this long -> every live point is treated as removed. */
    constexpr int kStaleTimeoutMs = 2000;
    constexpr int kStaleCheckIntervalMs = 500;

    /**
     * Snapshots (CURSORS/OBJECTS/BLOBS outputs) are pure live state and must
     * NOT carry the transient "event" tag — otherwise they are byte-identical
     * to the EVENTS stream items and downstream cannot tell state from delta.
     * Event copies (with the tag) go to the pending lists only. (2026-12-28)
     */
    QVariantMap withoutEventTag(QVariantMap ev)
    {
        ev.remove(QStringLiteral("event"));
        return ev;
    }
}

TuioReceiver::TuioReceiver(quint16 port, QObject *parent)
    : QObject(parent)
    , mPort(port)
{
    // Monotonic reference for the staleness clock; without start() elapsed()
    // is undefined and the disconnection clear frame would never fire.
    mClock.start();

    // Cross-thread queued signals: register built-in payload types or Qt
    // silently drops the delivery (same pitfall as OSCReceiver/OSCMessage).
    qRegisterMetaType<QVariantMap>("QVariantMap&");
    qRegisterMetaType<QVariantList>("QVariantList&");

    mStaleTimer = new QTimer(this);
    mStaleTimer->setInterval(kStaleCheckIntervalMs);
    connect(mStaleTimer, &QTimer::timeout, this, &TuioReceiver::checkStaleness);
    mStaleTimer->start();

    startClient();
}

TuioReceiver::~TuioReceiver()
{
    if (mStaleTimer) {
        mStaleTimer->stop();
    }
    stopClient();
}

void TuioReceiver::startClient()
{
    if (mClient) {
        return;
    }
    // TuioClient(port) owns a private UdpReceiver (oscpack socket thread).
    // connect(false) runs it in the background; callbacks arrive on that thread.
    mClient = new TUIO::TuioClient(static_cast<int>(mPort));
    mClient->addTuioListener(this);
    mClient->connect(false);
    if (mClient->isConnected()) {
        qDebug() << "[TuioReceiver] listening for TUIO/UDP on port" << mPort;
    } else {
        qWarning() << "[TuioReceiver] failed to start TUIO client on port" << mPort
                   << "(port busy or invalid)";
    }
}

void TuioReceiver::stopClient()
{
    if (!mClient) {
        return;
    }
    mClient->disconnect();   // joins the oscpack socket thread; callbacks stop
    mClient->removeTuioListener(this);
    delete mClient;
    mClient = nullptr;
}

void TuioReceiver::setPort(const int &port)
{
    if (port < 0 || port > 65535 || port == static_cast<int>(mPort)) {
        return;
    }
    mPort = static_cast<quint16>(port);
    if (mClient) {
        stopClient();
        startClient();
        qDebug() << "[TuioReceiver] rebound to UDP port" << mPort;
    }
}

void TuioReceiver::prepareToQuit()
{
    if (mStaleTimer) {
        mStaleTimer->stop();
    }
    stopClient();
}

void TuioReceiver::checkStaleness()
{
    QMutexLocker lock(&mStateMutex);
    const qint64 sinceActivity = mClock.elapsed() - mLastActivityMs.loadRelaxed();
    if (!mEverConnected || sinceActivity < kStaleTimeoutMs) {
        return;
    }
    emitClearFrame();
}

void TuioReceiver::emitClearFrame()
{
    // Caller must hold mStateMutex.
    QVariantList removed;
    for (auto it = mCursorSnapshots.constBegin(); it != mCursorSnapshots.constEnd(); ++it) {
        QVariantMap ev = it.value();
        ev.insert(QStringLiteral("event"), QStringLiteral("remove"));
        mPendingRemoved.append(ev);
    }
    mCursorSnapshots.clear();
    mObjectSnapshots.clear();
    mBlobSnapshots.clear();
    mEverConnected = false;
    mLastActivityMs.storeRelaxed(mClock.elapsed());

    QVariantMap frame;
    frame.insert(QStringLiteral("profile"), mLastProfile);
    frame.insert(QStringLiteral("fseq"), mFrameCounter++);
    frame.insert(QStringLiteral("added"), QVariantList());
    frame.insert(QStringLiteral("updated"), QVariantList());
    frame.insert(QStringLiteral("removed"), mPendingRemoved);
    mPendingAdded.clear();
    mPendingUpdated.clear();
    mPendingRemoved.clear();
    frame.insert(QStringLiteral("cursors"), QVariantList());
    frame.insert(QStringLiteral("objects"), QVariantList());
    frame.insert(QStringLiteral("blobs"), QVariantList());
    frame.insert(QStringLiteral("count"), 0);
    frame.insert(QStringLiteral("clear"), true);
    emit frameReceived(frame);
}

// ---------------------------------------------------------------------------
// TuioListener callbacks — oscpack socket thread
// ---------------------------------------------------------------------------

void TuioReceiver::addTuioCursor(TUIO::TuioCursor *tcur)
{
    QVariantMap ev = cursorToVariant(tcur);
    ev.insert(QStringLiteral("event"), QStringLiteral("add"));
    QMutexLocker lock(&mStateMutex);
    mCursorSnapshots.insert(tcur->getSessionID(), withoutEventTag(ev));
    mPendingAdded.append(ev);
    mLastProfile = QStringLiteral("2Dcur");
    mEverConnected = true;
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::updateTuioCursor(TUIO::TuioCursor *tcur)
{
    QVariantMap ev = cursorToVariant(tcur);
    ev.insert(QStringLiteral("event"), QStringLiteral("update"));
    QMutexLocker lock(&mStateMutex);
    mCursorSnapshots.insert(tcur->getSessionID(), withoutEventTag(ev));
    mPendingUpdated.append(ev);
    mLastProfile = QStringLiteral("2Dcur");
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::removeTuioCursor(TUIO::TuioCursor *tcur)
{
    QVariantMap ev = cursorToVariant(tcur);
    ev.insert(QStringLiteral("event"), QStringLiteral("remove"));
    QMutexLocker lock(&mStateMutex);
    mCursorSnapshots.remove(tcur->getSessionID());
    mPendingRemoved.append(ev);
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::addTuioObject(TUIO::TuioObject *tobj)
{
    QVariantMap ev = objectToVariant(tobj);
    ev.insert(QStringLiteral("event"), QStringLiteral("add"));
    QMutexLocker lock(&mStateMutex);
    mObjectSnapshots.insert(tobj->getSessionID(), withoutEventTag(ev));
    mPendingAdded.append(ev);
    mLastProfile = QStringLiteral("2Dobj");
    mEverConnected = true;
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::updateTuioObject(TUIO::TuioObject *tobj)
{
    QVariantMap ev = objectToVariant(tobj);
    ev.insert(QStringLiteral("event"), QStringLiteral("update"));
    QMutexLocker lock(&mStateMutex);
    mObjectSnapshots.insert(tobj->getSessionID(), withoutEventTag(ev));
    mPendingUpdated.append(ev);
    mLastProfile = QStringLiteral("2Dobj");
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::removeTuioObject(TUIO::TuioObject *tobj)
{
    QVariantMap ev = objectToVariant(tobj);
    ev.insert(QStringLiteral("event"), QStringLiteral("remove"));
    QMutexLocker lock(&mStateMutex);
    mObjectSnapshots.remove(tobj->getSessionID());
    mPendingRemoved.append(ev);
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::addTuioBlob(TUIO::TuioBlob *tblb)
{
    QVariantMap ev = blobToVariant(tblb);
    ev.insert(QStringLiteral("event"), QStringLiteral("add"));
    QMutexLocker lock(&mStateMutex);
    mBlobSnapshots.insert(tblb->getSessionID(), withoutEventTag(ev));
    mPendingAdded.append(ev);
    mLastProfile = QStringLiteral("2Dblb");
    mEverConnected = true;
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::updateTuioBlob(TUIO::TuioBlob *tblb)
{
    QVariantMap ev = blobToVariant(tblb);
    ev.insert(QStringLiteral("event"), QStringLiteral("update"));
    QMutexLocker lock(&mStateMutex);
    mBlobSnapshots.insert(tblb->getSessionID(), withoutEventTag(ev));
    mPendingUpdated.append(ev);
    mLastProfile = QStringLiteral("2Dblb");
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::removeTuioBlob(TUIO::TuioBlob *tblb)
{
    QVariantMap ev = blobToVariant(tblb);
    ev.insert(QStringLiteral("event"), QStringLiteral("remove"));
    QMutexLocker lock(&mStateMutex);
    mBlobSnapshots.remove(tblb->getSessionID());
    mPendingRemoved.append(ev);
    mLastActivityMs.storeRelaxed(mClock.elapsed());
}

void TuioReceiver::refresh(TUIO::TuioTime ftime)
{
    Q_UNUSED(ftime);
    // Bundle boundary: ship everything buffered so far as one frame.
    QVariantList cursors, objects, blobs;
    QVariantList added, updated, removed;
    int count = 0;
    {
        QMutexLocker lock(&mStateMutex);
        if (!mEverConnected) {
            return;   // nothing ever connected: suppress empty heartbeat frames
        }
        // Receiving a valid fseq bundle means the source is alive, even when
        // every set was swallowed by TuioClient's bit-exact static-point gate
        // (zero update callbacks). Refreshing here is what keeps a MOTIONLESS
        // cursor/object/blob from being falsely reaped by checkStaleness()
        // after kStaleTimeoutMs — its mLastActivityMs would otherwise freeze
        // at the add/update moment forever. (2026-12-28 object-disappears bug)
        mLastActivityMs.storeRelaxed(mClock.elapsed());

        /**
         * 【per-item 事件标记 2026-12-28】EVENTS 独立端口取消后，add/update/
         * remove 语义改为内嵌在快照项的 event 字段：
         *   - 本帧新增/变化的项带 event="add"/"update"，静止项不带 event；
         *   - 本帧移除的项以 event="remove" 附在快照尾部，仅随本帧出现一次。
         * 时序依据：TuioClient 在同一 bundle 内先派发 add/update/remove 回调
         * （写入 pending 列表），fseq 末尾才调 refresh——先清后填不会抹掉本
         * 帧刚打上的标记。pending 列表混装三种 profile，回填按 item 的
         * profile 字段过滤，避免多源同 session id 时错标。
         */
        auto retag = [](QMap<int, QVariantMap> &snapshots,
                        const QString &profile,
                        const QVariantList &pendingAdded,
                        const QVariantList &pendingUpdated,
                        const QVariantList &pendingRemoved,
                        QVariantList &out) {
            for (auto it = snapshots.begin(); it != snapshots.end(); ++it) {
                it.value().remove(QStringLiteral("event"));
            }
            auto tagChanged = [&](const QVariantList &events, const char *kind) {
                for (const QVariant &v : events) {
                    const QVariantMap m = v.toMap();
                    if (m.value(QStringLiteral("profile")).toString() != profile) {
                        continue;
                    }
                    const auto it = snapshots.find(m.value(QStringLiteral("id")).toInt());
                    if (it != snapshots.end()) {
                        it.value().insert(QStringLiteral("event"), QLatin1String(kind));
                    }
                }
            };
            tagChanged(pendingAdded, "add");
            tagChanged(pendingUpdated, "update");
            for (auto it = snapshots.constBegin(); it != snapshots.constEnd(); ++it) {
                out.append(it.value());
            }
            for (const QVariant &v : pendingRemoved) {
                const QVariantMap m = v.toMap();
                if (m.value(QStringLiteral("profile")).toString() != profile) {
                    continue;
                }
                QVariantMap ev = m;
                ev.insert(QStringLiteral("event"), QStringLiteral("remove"));
                out.append(ev);
            }
        };
        retag(mCursorSnapshots, QStringLiteral("2Dcur"), mPendingAdded, mPendingUpdated, mPendingRemoved, cursors);
        retag(mObjectSnapshots, QStringLiteral("2Dobj"), mPendingAdded, mPendingUpdated, mPendingRemoved, objects);
        retag(mBlobSnapshots, QStringLiteral("2Dblb"), mPendingAdded, mPendingUpdated, mPendingRemoved, blobs);

        count = mCursorSnapshots.size();
        added = mPendingAdded;
        updated = mPendingUpdated;
        removed = mPendingRemoved;
        mPendingAdded.clear();
        mPendingUpdated.clear();
        mPendingRemoved.clear();
    }

    QVariantMap frame;
    frame.insert(QStringLiteral("profile"), mLastProfile);
    frame.insert(QStringLiteral("fseq"), mFrameCounter++);
    frame.insert(QStringLiteral("added"), added);
    frame.insert(QStringLiteral("updated"), updated);
    frame.insert(QStringLiteral("removed"), removed);
    frame.insert(QStringLiteral("cursors"), cursors);
    frame.insert(QStringLiteral("objects"), objects);
    frame.insert(QStringLiteral("blobs"), blobs);
    frame.insert(QStringLiteral("count"), count);
    emit frameReceived(frame);
}

QVariantMap TuioReceiver::cursorToVariant(TUIO::TuioCursor *tcur) const
{
    QVariantMap ev;
    ev.insert(QStringLiteral("id"), tcur->getSessionID());
    ev.insert(QStringLiteral("profile"), QStringLiteral("2Dcur"));
    ev.insert(QStringLiteral("x"), static_cast<double>(tcur->getX()));
    ev.insert(QStringLiteral("y"), static_cast<double>(tcur->getY()));
    ev.insert(QStringLiteral("vx"), static_cast<double>(tcur->getXSpeed()));
    ev.insert(QStringLiteral("vy"), static_cast<double>(tcur->getYSpeed()));
    ev.insert(QStringLiteral("m"), static_cast<double>(tcur->getMotionSpeed()));
    return ev;
}

QVariantMap TuioReceiver::objectToVariant(TUIO::TuioObject *tobj) const
{
    QVariantMap ev;
    ev.insert(QStringLiteral("id"), tobj->getSessionID());
    ev.insert(QStringLiteral("classId"), tobj->getSymbolID());
    ev.insert(QStringLiteral("profile"), QStringLiteral("2Dobj"));
    ev.insert(QStringLiteral("x"), static_cast<double>(tobj->getX()));
    ev.insert(QStringLiteral("y"), static_cast<double>(tobj->getY()));
    ev.insert(QStringLiteral("angle"), static_cast<double>(tobj->getAngle()));
    ev.insert(QStringLiteral("vx"), static_cast<double>(tobj->getXSpeed()));
    ev.insert(QStringLiteral("vy"), static_cast<double>(tobj->getYSpeed()));
    ev.insert(QStringLiteral("va"), static_cast<double>(tobj->getRotationSpeed()));
    ev.insert(QStringLiteral("m"), static_cast<double>(tobj->getMotionSpeed()));
    ev.insert(QStringLiteral("r"), static_cast<double>(tobj->getRotationAccel()));
    return ev;
}

QVariantMap TuioReceiver::blobToVariant(TUIO::TuioBlob *tblb) const
{
    QVariantMap ev;
    ev.insert(QStringLiteral("id"), tblb->getSessionID());
    ev.insert(QStringLiteral("profile"), QStringLiteral("2Dblb"));
    ev.insert(QStringLiteral("x"), static_cast<double>(tblb->getX()));
    ev.insert(QStringLiteral("y"), static_cast<double>(tblb->getY()));
    ev.insert(QStringLiteral("angle"), static_cast<double>(tblb->getAngle()));
    ev.insert(QStringLiteral("w"), static_cast<double>(tblb->getWidth()));
    ev.insert(QStringLiteral("h"), static_cast<double>(tblb->getHeight()));
    ev.insert(QStringLiteral("area"), static_cast<double>(tblb->getArea()));
    return ev;
}
