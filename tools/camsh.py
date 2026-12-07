#!/usr/bin/env python3
"""Run a shell command on the camera via its SD-card telnet shell (port 2323, no login).

Usage: camsh.py 'command' [--host 10.0.0.140] [--port 2323] [--timeout 20]
Prints the command's output. Output is delimited with markers so prompts and echo are stripped.
"""
import argparse
import socket
import sys
import time
import uuid

IAC = 255


def strip_telnet(data: bytes) -> bytes:
    """Remove telnet negotiation sequences (IAC ...)."""
    out = bytearray()
    i = 0
    while i < len(data):
        b = data[i]
        if b == IAC and i + 1 < len(data):
            cmd = data[i + 1]
            if cmd in (251, 252, 253, 254) and i + 2 < len(data):  # WILL/WONT/DO/DONT opt
                i += 3
                continue
            if cmd == 250:  # SB ... IAC SE
                end = data.find(bytes([IAC, 240]), i + 2)
                i = len(data) if end == -1 else end + 2
                continue
            i += 2
            continue
        out.append(b)
        i += 1
    return bytes(out)


def run(cmd: str, host: str, port: int, timeout: float) -> str:
    tag = uuid.uuid4().hex[:8]
    start, end = f"__S{tag}__", f"__E{tag}__"
    s = socket.create_connection((host, port), timeout=10)
    s.settimeout(1)
    time.sleep(0.5)
    try:
        s.recv(65536)
    except socket.timeout:
        pass
    # Split markers so the echoed command line never matches them.
    line = f"echo {start[:4]}''{start[4:]}; {cmd} 2>&1; echo {end[:4]}''{end[4:]}\n"
    s.sendall(line.encode())
    buf = b""
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            chunk = s.recv(65536)
            if not chunk:
                break
            buf += chunk
            if end.encode() in strip_telnet(buf).split(start.encode(), 1)[-1]:
                break
        except socket.timeout:
            continue
    s.sendall(b"exit\n")
    s.close()
    text = strip_telnet(buf).decode("utf-8", "replace").replace("\r", "")
    if start in text:
        text = text.split(start, 1)[1]
    if end in text:
        text = text.split(end, 1)[0]
    return text.strip("\n")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd")
    ap.add_argument("--host", default="10.0.0.140")
    ap.add_argument("--port", type=int, default=2323)
    ap.add_argument("--timeout", type=float, default=20)
    a = ap.parse_args()
    print(run(a.cmd, a.host, a.port, a.timeout))
