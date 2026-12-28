// TuioProbe — headless end-to-end probe for the TUIO receiver stack.
// Usage: TuioProbe.exe [port] [seconds]
// Prints frame summaries (throttled) and a final tally; used together with
// tools/tuio_test_sender.py to validate TuioReceiver + Tuio11.dll without GUI.

#include <QCoreApplication>
#include <QTimer>
#include <cstdio>

#include "Common/Devices/TuioReceiver/TuioReceiver.h"

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const quint16 port = argc > 1 ? quint16(atoi(argv[1])) : 3333;
    const int runSeconds = argc > 2 ? atoi(argv[2]) : 8;

    TuioReceiver rx(port);

    int frameCount = 0;
    int clearCount = 0;
    int cursorPeak = 0;
    int objectPeak = 0;
    int updatedTotal = 0;

    QObject::connect(&rx, &TuioReceiver::frameReceived,
                     &rx, [&](const QVariantMap &f) {
        ++frameCount;
        const bool clear = f.value(QStringLiteral("clear")).toBool();
        const int cursors = f.value(QStringLiteral("cursors")).toList().size();
        const int objects = f.value(QStringLiteral("objects")).toList().size();
        const int added = f.value(QStringLiteral("added")).toList().size();
        const int updated = f.value(QStringLiteral("updated")).toList().size();
        const int removed = f.value(QStringLiteral("removed")).toList().size();
        cursorPeak = qMax(cursorPeak, cursors);
        objectPeak = qMax(objectPeak, objects);
        updatedTotal += updated;
        if (clear) {
            ++clearCount;
        }
        // Print frames with activity plus every 120th frame to stay readable.
        if (clear || added > 0 || updated > 0 || removed > 0 || (f.value(QStringLiteral("fseq")).toInt() % 120) == 0) {
            std::printf("[fseq %4d] cursors=%d objects=%d +%d ~%d -%d%s\n",
                        f.value(QStringLiteral("fseq")).toInt(),
                        cursors, objects, added, updated, removed,
                        clear ? " CLEAR" : "");
        }
    });

    QTimer::singleShot((runSeconds + 3) * 1000, &rx, [&app]() {
        QCoreApplication::quit();
    });

    std::printf("TuioProbe: listening on UDP %d for %d s (+3 s clear window)\n",
                int(port), runSeconds);
    const int rc = app.exec();
    std::printf("summary: frames=%d clear=%d cursorPeak=%d objectPeak=%d updatedTotal=%d\n",
                frameCount, clearCount, cursorPeak, objectPeak, updatedTotal);
    return rc;
}
