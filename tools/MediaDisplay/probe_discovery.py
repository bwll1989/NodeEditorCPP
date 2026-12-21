"""Send a flow_discover probe over UDP 8993 and print every reply.

Usage:
    python tools/MediaDisplay/probe_discovery.py [--timeout 900]

Prints one line per reply with the decoded endpoint fields. Useful to verify
that MergeLink and MergePlayer both answer on the shared discovery port.
"""

import argparse
import json
import socket
import sys
import time

DISCOVERY_PORT = 8993
REQUEST = b'{"type":"flow_discover","v":1}'


def main() -> int:
    parser = argparse.ArgumentParser(description="Probe MergeLink/MergePlayer discovery")
    parser.add_argument("--timeout", type=int, default=900, help="listen window in ms")
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.settimeout(0.12)
    try:
        sock.bind(("0.0.0.0", 0))
        sock.sendto(REQUEST, ("255.255.255.255", DISCOVERY_PORT))
        sock.sendto(REQUEST, ("127.0.0.1", DISCOVERY_PORT))
    except OSError as exc:
        print(f"send failed: {exc}")
        return 2

    replies = []
    deadline = time.monotonic() + args.timeout / 1000.0
    while time.monotonic() < deadline:
        try:
            data, addr = sock.recvfrom(2048)
        except socket.timeout:
            continue
        except OSError:
            break
        try:
            payload = json.loads(data.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            continue
        if payload.get("type") != "flow_discover_reply":
            continue
        key = (payload.get("kind", "?"), payload.get("host"), payload.get("port"))
        if key not in [r[0] for r in replies]:
            replies.append((key, payload, addr))

    sock.close()
    if not replies:
        print("no discovery replies")
        return 1
    for (_, payload, addr) in replies:
        print(json.dumps(payload, ensure_ascii=False, sort_keys=True),
              f" <- {addr[0]}:{addr[1]}")
    print(f"total: {len(replies)} reply(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
