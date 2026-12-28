//
// Created by WuBin on 2026/12/28.
//
// Headless TUIO server probe — exercises the exact TuioServer call sequence
// used by the removed TuioOutNode (initFrame -> add/update/removeTuioCursor -> commitFrame);
// now serves as the canonical TUIO/UDP emitter for TuioIn regression tests
// so the produced wire format can be verified with TuioDump/TuioProbe without
// launching the GUI.
//
// Usage: TuioServe.exe [port] [seconds]   (defaults: 3333, 5 s)

#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

#include <TUIO/TuioServer.h>
#include <TUIO/TuioTime.h>

int main(int argc, char **argv)
{
    const int port = (argc > 1) ? atoi(argv[1]) : 3333;
    const int seconds = (argc > 2) ? atoi(argv[2]) : 5;
    const int frames = seconds * 60;

    TUIO::TuioServer *server = new TUIO::TuioServer("127.0.0.1", port);
    std::printf("TuioServe: sending 2Dcur to 127.0.0.1:%d for %d s\n", port, seconds);

    TUIO::TuioCursor *a = nullptr;
    TUIO::TuioCursor *b = nullptr;

    for (int frame = 0; frame < frames; ++frame) {
        const float t = frame / 60.0f;
        server->initFrame(TUIO::TuioTime::getSessionTime());

        // cursor a: appears with the first frame, lifts at the 2/3 mark
        if (!a) {
            a = server->addTuioCursor(0.5f, 0.75f);
        } else if (frame >= seconds * 40) {
            server->removeTuioCursor(a);
            a = nullptr;
        } else {
            server->updateTuioCursor(a, 0.5f + 0.25f * std::sin(t * 2.0f), 0.75f);
        }

        // cursor b: appears with a, keeps moving until the end
        if (!b) {
            b = server->addTuioCursor(0.25f, 0.25f);
        } else {
            server->updateTuioCursor(b,
                                     0.25f + 0.05f * std::sin(t),
                                     0.25f + 0.20f * std::cos(t * 1.7f));
        }

        server->commitFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    // Final frame: lift whatever is still down (mirrors the official TuioServer usage the removed TuioOutNode had
    // disconnect-as-empty-list behavior).
    server->initFrame(TUIO::TuioTime::getSessionTime());
    if (a) server->removeTuioCursor(a);
    if (b) server->removeTuioCursor(b);
    server->commitFrame();

    std::printf("TuioServe: done (%d frames)\n", frames);
    delete server;
    return 0;
}
