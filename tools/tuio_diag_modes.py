# Binary-search the cursor drop: which bundle trait kills cursor dispatch?
#   mode=shuffle  : single profile 2Dcur, order [alive, fseq, set, set]
#   mode=mixed    : cur+obj in one bundle, each canonical order
#   mode=canon    : single profile 2Dcur, canonical [set, set, alive, fseq]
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=3333)
    ap.add_argument("--seconds", type=float, default=3.0)
    ap.add_argument("--mode", choices=["shuffle", "mixed", "canon"], default="shuffle")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    target = ("127.0.0.1", args.port)
    start = time.time()
    frame = 0
    while time.time() - start < args.seconds:
        t = time.time() - start
        cur_msgs = []
        for sid in (0, 1):
            x = 0.5 + 0.25 * math.sin(t * 2.0 + sid)
            y = 0.5 + 0.25 * math.cos(t * 1.7 + sid)
            cur_msgs.append(build_msg("/tuio/2Dcur", ["set", sid, x, y, 0.01, -0.01, 0.0]))
        cur_msgs.append(build_msg("/tuio/2Dcur", ["alive", 0, 1]))
        cur_msgs.append(build_msg("/tuio/2Dcur", ["fseq", frame]))

        obj_msgs = []
        angle = (t * 0.5) % (2.0 * math.pi)
        obj_msgs.append(build_msg("/tuio/2Dobj", ["set", 10, 42, 0.5, 0.5, angle, 0.0, 0.0, 0.0, 0.0, 0.0]))
        obj_msgs.append(build_msg("/tuio/2Dobj", ["alive", 10]))
        obj_msgs.append(build_msg("/tuio/2Dobj", ["fseq", frame]))

        if args.mode == "shuffle":
            # Adversarial case (NOT spec-compliant): fseq arrives before the
            # set messages. TUIO11's TuioClient dispatches on fseq, so the
            # pending sets miss their frame and cursor events never fire.
            msgs = [cur_msgs[2], cur_msgs[3], cur_msgs[0], cur_msgs[1]]  # alive, fseq, set, set
        elif args.mode == "mixed":
            msgs = cur_msgs + obj_msgs  # each canonical, both profiles one bundle
        else:
            msgs = cur_msgs  # single profile canonical

        out = bytearray(b"#bundle\x00") + int(0).to_bytes(8, "big")
        for m in msgs:
            dg = m.dgram
            out += len(dg).to_bytes(4, "big") + dg
        sock.sendto(bytes(out), target)
        frame += 1
        time.sleep(1.0 / 60)
    print(f"{args.mode} burst done: {frame} frames")


if __name__ == "__main__":
    main()
