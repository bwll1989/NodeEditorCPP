# Canonical-order TUIO burst: sets first, then alive, then fseq.
import math
import socket
import time


def build_msg(address, args):
    from pythonosc.osc_message_builder import OscMessageBuilder
    mb = OscMessageBuilder(address)
    for value in args:
        if isinstance(value, str):
            mb.add_arg(value)
        elif isinstance(value, int) and not isinstance(value, bool):
            mb.add_arg(value, arg_type="i")
        else:
            # TUIO floats (x/y/vx/vy/m) must stay float32 even for 0.0;
            # oscpack rejects a set message whose float slot carries int32.
            mb.add_arg(float(value), arg_type="f")
    return mb.build()


sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
target = ("127.0.0.1", 3333)
start = time.time()
frame = 0
while time.time() - start < 4.0:
    t = time.time() - start
    msgs = []
    for sid in (0, 1):
        x = 0.5 + 0.25 * math.sin(t * 2.0 + sid)
        y = 0.5 + 0.25 * math.cos(t * 1.7 + sid)
        msgs.append(build_msg("/tuio/2Dcur", ["set", sid, x, y, 0.01, -0.01, 0.0]))
    msgs.append(build_msg("/tuio/2Dcur", ["alive", 0, 1]))
    msgs.append(build_msg("/tuio/2Dcur", ["fseq", frame]))
    out = bytearray(b"#bundle\x00") + int(0).to_bytes(8, "big")
    for m in msgs:
        dg = m.dgram
        out += len(dg).to_bytes(4, "big") + dg
    sock.sendto(bytes(out), target)
    frame += 1
    time.sleep(1.0 / 60)
print(f"canonical burst done: {frame} frames")
