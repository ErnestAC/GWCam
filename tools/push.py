#!/usr/bin/env python3
"""Copy a local file onto the camera: push.py LOCAL REMOTE [--mode 755]

The camera pulls the file from this machine over a one-shot TCP connection using the
busybox nc on the SD card, then the md5 is checked on both ends. Needs the dev shell (port 2323).
"""
import argparse
import hashlib
import socket
import sys
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from camsh import run  # noqa: E402

NC = "/mnt/Factory/custom/busybox nc"


def local_ip_towards(host):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect((host, 9))
    ip = s.getsockname()[0]
    s.close()
    return ip


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("local")
    ap.add_argument("remote")
    ap.add_argument("--mode", default="")
    ap.add_argument("--host", default="10.0.0.140")
    a = ap.parse_args()

    data = Path(a.local).read_bytes()
    md5 = hashlib.md5(data).hexdigest()
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", 0))
    srv.listen(1)
    srv.settimeout(30)
    port = srv.getsockname()[1]
    me = local_ip_towards(a.host)

    def serve():
        c, _ = srv.accept()
        c.sendall(data)
        c.close()

    t = threading.Thread(target=serve, daemon=True)
    t.start()
    tmp = a.remote + ".part"
    chmod = f" && chmod {a.mode} '{a.remote}'" if a.mode else ""
    out = run(f"{NC} {me} {port} > '{tmp}' && md5sum '{tmp}' | cut -d' ' -f1 && mv '{tmp}' '{a.remote}'{chmod}",
              a.host, 2323, 60)
    t.join(5)
    remote_md5 = out.strip().splitlines()[-1] if out.strip() else ""
    if remote_md5 != md5:
        print(f"FAILED: local {md5} remote {out.strip()!r}")
        sys.exit(1)
    print(f"ok {a.remote} ({len(data)} bytes, md5 {md5})")


if __name__ == "__main__":
    main()
