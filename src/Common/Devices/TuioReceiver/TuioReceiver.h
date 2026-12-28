//
// Created by WuBin on 2026/12/28.
//
// TUIO 1.1 receiver — Qt bridge over the official TUIO11_CPP reference
// implementation (3rdParty/TUIO11_CPP, LGPL-3.0, built as Tuio11.dll).
//
// Threading model: TuioClient owns an oscpack UDP socket running on its own
// Win32 thread; every TuioListener callback fires on that socket thread. This
// QObject stays on the creating (main) thread and re-emits one aggregated
// frame per OSC bundle via frameReceived(QVariantMap) — an automatic queued
// connection carries it back to the node thread. Only built-in metatype
// payloads cross threads; raw TUIO pointers never leave the callbacks
// (see the 2026-11-13 OSC/OSCMessage metatype lesson).
//
// Frame contract (TUIO 1.1):
//   callbacks are buffered between refresh(TuioTime) calls (= one OSC bundle)
//   and shipped as a single QVariantMap frame. If the tracker dies without
//   remove messages, a watchdog synthesizes a "clear" frame after 2s of
//   silence, because the TUIO protocol has no session teardown notification.
//
// Coordinates stay raw TUIO (normalized 0..1, origin bottom-left); flipping /
// pixel mapping is a consumer-side concern.

#ifndef NODEEDITORCPP_TUIORECEIVER_H
#define NODEEDITORCPP_TUIORECEIVER_H

#include <QObject>
#include <QTimer>
#include <QElapsedTimer>
#include <QAtomicInt>
#include <QMap>
#include <QMutex>
#include <QVariantMap>
#include <QVariantList>
#include "TUIO/TuioListener.h"

namespace TUIO {
    class TuioClient;
    class TuioObject;
    class TuioCursor;
    class TuioBlob;
    class TuioTime;
}

class QTimer;

class TuioReceiver : public QObject, public TUIO::TuioListener {
    Q_OBJECT
public:
    explicit TuioReceiver(quint16 port = 3333, QObject *parent = nullptr);
    ~TuioReceiver() override;

    // ---- TUIO::TuioListener (called on the oscpack socket thread) ----
    void addTuioObject(TUIO::TuioObject *tobj) override;
    void updateTuioObject(TUIO::TuioObject *tobj) override;
    void removeTuioObject(TUIO::TuioObject *tobj) override;
    void addTuioCursor(TUIO::TuioCursor *tcur) override;
    void updateTuioCursor(TUIO::TuioCursor *tcur) override;
    void removeTuioCursor(TUIO::TuioCursor *tcur) override;
    void addTuioBlob(TUIO::TuioBlob *tblb) override;
    void updateTuioBlob(TUIO::TuioBlob *tblb) override;
    void removeTuioBlob(TUIO::TuioBlob *tblb) override;
    void refresh(TUIO::TuioTime ftime) override;

    quint16 port() const { return mPort; }

signals:
    /**
     * One aggregated frame per OSC bundle. Layout:
     *   profile : QString        dominant profile of this frame (2Dcur/2Dobj/2Dblb)
     *   fseq    : long           receiver-side frame counter (monotonic)
     *   added   : QVariantList   [{event, id, profile, x, y, ...}] born this frame
     *   updated : QVariantList   [{event, id, profile, x, y, ...}] moved this frame
     *   removed : QVariantList   [{event, id, profile, ...}] gone this frame
     *   cursors : QVariantList   live snapshot; items changed this frame carry
     *                            event="add"/"update", items removed this frame
     *                            ride along at the tail with event="remove"
     *                            (gone by the next frame), motionless items
     *                            carry no event field (2026-12-28 contract)
     *   objects : QVariantList   live fiducial snapshot (same event-tag rules)
     *   blobs   : QVariantList   live blob snapshot (same event-tag rules)
     *   count   : int            number of live cursors (excluding remove riders)
     *   clear   : bool           true only on the stale-watchdog flush frame
     */
    void frameReceived(const QVariantMap &frame);

public slots:
    void setPort(const int &port);
    void prepareToQuit();

private slots:
    void checkStaleness();

private:
    void startClient();
    void stopClient();
    void emitClearFrame();

    QVariantMap cursorToVariant(TUIO::TuioCursor *tcur) const;
    QVariantMap objectToVariant(TUIO::TuioObject *tobj) const;
    QVariantMap blobToVariant(TUIO::TuioBlob *tblb) const;

    quint16 mPort;
    TUIO::TuioClient *mClient = nullptr;

    // ---- shared state: socket thread (listener callbacks) <-> main thread
    //      (stale watchdog). Everything below is guarded by mStateMutex. ----
    QMutex mStateMutex;
    QMap<int, QVariantMap> mCursorSnapshots;   // session id -> point state
    QMap<int, QVariantMap> mObjectSnapshots;   // session id -> object state
    QMap<int, QVariantMap> mBlobSnapshots;     // session id -> blob state
    QVariantList mPendingAdded;                // add events since last refresh
    QVariantList mPendingUpdated;              // update events since last refresh
    QVariantList mPendingRemoved;              // remove events since last refresh
    QString mLastProfile = QStringLiteral("2Dcur");
    bool mEverConnected = false;
    int mFrameCounter = 0;                     // socket-thread only (refresh)

    QTimer *mStaleTimer = nullptr;             // main-thread watchdog
    QElapsedTimer mClock;                      // monotonic; started at construction
    QAtomicInt mLastActivityMs{0};             // steady clock, ms
};

#endif //NODEEDITORCPP_TUIORECEIVER_H
