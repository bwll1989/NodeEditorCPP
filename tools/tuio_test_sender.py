# TUIO 1.1 test sender - regression tool for the TuioInNode plugin.
#
# Emits one OSC bundle per frame containing fseq + alive + N x set messages
# for /tuio/2Dcur (circulating cursors) and /tuio/2Dobj (rotating fiducial),
# then goes silent: the node under test must emit a "clear" frame ~2s later.
#
# Usage:
#   python tools/tuio_test_sender.py [--host 127.0.0.1] [--port 3333]
#                                    [--fps 60] [--seconds 10] [--cursors 3]
#
# Requires: pip install python-osc

import argparse
import math
import socket
import time

from pythonosc.osc_message_builder import OscMessageBuilder


def build_msg(address, args):
    mb = OscMessageBuilder(address)
    for value in args:
        if isinstance(value, str):
            mb.add_arg(value)
        elif isinstance(value, int) and not isinstance(value, bool):
            mb.add_arg(value, arg_type="i")
        else:
            mb.add_arg(float(value), arg_type="f")
    return mb.build()


def build_bundle(messages):
    dgrams = bytearray(b"#bundle\x00")
    dgrams += int(0).to_bytes(8, "big")  # timetag: play immediately
    for msg in messages:
        dgram = msg.dgram
        dgrams += len(dgram).to_bytes(4, "big")
        dgrams += dgram
    return bytes(dgrams)


def main():
    ap = argparse.ArgumentParser(description="TUIO 1.1 test sender")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=3333)
    ap.add_argument("--fps", type=int, default=60)
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--cursors", type=int, default=2)
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    target = (args.host, args.port)
    period = 1.0 / max(1, args.fps)

    start = time.time()
    next_frame = start
    frame = 0

    print(f"sending TUIO 1.1 to {target[0]}:{target[1]} "
          f"({args.cursors} cursors + 1 fiducial, {args.fps} fps, {args.seconds}s)")

    while True:
        now = time.time()
        if now - start >= args.seconds:
            break
        t = now - start

        messages = []
        alive_ids = list(range(args.cursors))
        for sid in alive_ids:
            phase = t * 2.0 + sid * 2.1
            x = 0.5 + 0.25 * math.sin(phase)
            y = 0.5 + 0.25 * math.cos(phase * 1.7)
            messages.append(build_msg("/tuio/2Dcur",
                                      ["set", sid, x, y, 0.01, -0.01, 0.0]))
        messages.append(build_msg("/tuio/2Dcur", ["alive"] + alive_ids))
        messages.append(build_msg("/tuio/2Dcur", ["fseq", frame]))

        obj_angle = (t * 0.5) % (2.0 * math.pi)
        messages.append(build_msg("/tuio/2Dobj",
                                  ["set", 10, 42, 0.5, 0.5, obj_angle,
                                   0.0, 0.0, 0.0, 0.0, 0.0]))
        messages.append(build_msg("/tuio/2Dobj", ["alive", 10]))
        messages.append(build_msg("/tuio/2Dobj", ["fseq", frame]))

        # Canonical frame order: sets -> alive -> fseq. TUIO11's TuioClient
        # dispatches pending add/update events when fseq arrives, so fseq
        # MUST be the last message of the frame (reacTIVision/TouchDesigner
        # behave the same way); shuffled orders silently drop cursor events.
        sock.sendto(build_bundle(messages), target)
        frame += 1
        next_frame += period
        pause = next_frame - time.time()
        if pause > 0:
            time.sleep(pause)

    print(f"stream ended after {frame} frames; "
          f"receiver should emit a clear frame ~2s from now")


if __name__ == "__main__":
    main()
