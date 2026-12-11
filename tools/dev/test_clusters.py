"""
Probe DX-cluster telnet servers: connect, log in, ask for spots, count spots.

Usage:
    python tools/dev/test_clusters.py [--call M1RXO] [--seconds 10] [host:port ...]

With no host arguments the built-in candidate list is probed.  The script
recognises both spot formats:

  * live feed:  `DX de SPOTTER:   14074.0  CALL  comment  1234Z`
  * SH/DX dump: `  14074.0  CALL  08-Dec-2026 1234Z  comment  <SPOTTER>`

A server is WORKING only if it delivers at least one spot line.  A server that
logs in but sends no spots inside the window reports LOGIN (it may be quiet).
"""
from __future__ import annotations

import argparse
import re
import socket
import sys
import time

CANDIDATES = [
    ("dxspots.com", 23),
    ("dxc.ve7cc.net", 23),
    ("dxc.wb3ffv.us", 7300),
    ("dxc.w3lpl.net", 7373),
    ("dxc.k1ttt.net", 7373),
    ("dxc.dxusa.net", 7373),
    ("dxspider.co.uk", 7300),
    ("dxc.w1nr.net", 7300),
    ("telnet.reversebeacon.net", 7000),
    ("dxc.nc7j.com", 7373),
    ("dxheat.com", 7300),
    ("pota-cluster.iz2lsc.eu", 7373),
    ("s50clx.infrax.si", 41112),
]

# SH/DX table row: leading spaces, frequency, call, dd-Mon-yyyy.
TABLE_SPOT_RE = re.compile(
    r"^\s*\d+(?:\.\d+)?\s+\S+\s+\d{1,2}-[A-Z][a-z]{2}-\d{4}"
)
LOGIN_HINTS = (
    "hello ",
    "logged in",
    "welcome",
    " de ",
    "please enter your name",
)


def probe(host: str, port: int, call: str, seconds: float) -> dict:
    result = {
        "host": host,
        "port": port,
        "connect": False,
        "login": False,
        "spots": 0,
        "error": "",
        "sample": "",
        "reply": "",
    }
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(6.0)
    try:
        s.connect((host, port))
        result["connect"] = True

        # Some clusters print a node/prompt first; give them a moment.
        banner = b""
        s.settimeout(2.0)
        try:
            while len(banner) < 4096:
                chunk = s.recv(1024)
                if not chunk:
                    break
                banner += chunk
                low = banner.lower()
                if b"enter your call" in low or b"login" in low:
                    break
        except socket.timeout:
            pass

        s.sendall((call + "\n").encode())
        time.sleep(1.0)
        # DXSpider uses SH/DX, AR-Cluster/CC use SHOW/DX; send both.
        s.sendall(b"SH/DX\n")
        time.sleep(0.5)
        s.sendall(b"SHOW/DX\n")

        s.settimeout(seconds)
        buf = banner
        deadline = time.time() + seconds
        while time.time() < deadline:
            s.settimeout(max(0.2, deadline - time.time()))
            try:
                chunk = s.recv(4096)
            except socket.timeout:
                break
            if not chunk:
                break
            buf += chunk
        text = buf.decode("latin-1", "replace")
        lines = [ln.rstrip() for ln in text.splitlines() if ln.strip()]

        spots = [
            ln
            for ln in lines
            if "DX de " in ln or TABLE_SPOT_RE.match(ln)
        ]
        result["spots"] = len(spots)
        if spots:
            result["sample"] = spots[0].strip()

        low = text.lower()
        result["login"] = any(h in low for h in LOGIN_HINTS) or bool(spots)

        reply = [
            ln.strip()
            for ln in lines
            if "DX de " not in ln and not TABLE_SPOT_RE.match(ln)
        ]
        # Prefer lines that mention hello/login/name; otherwise first few.
        interesting = [
            ln for ln in reply
            if any(w in ln.lower() for w in ("hello", "login", "logged", "call", "name"))
        ]
        result["reply"] = " | ".join((interesting or reply)[:3])[:240]
    except Exception as exc:  # noqa: BLE001 - report any failure verbatim
        result["error"] = f"{type(exc).__name__}: {exc}"
    finally:
        try:
            s.close()
        except OSError:
            pass
    return result


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--call", default="M1RXO")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("targets", nargs="*", help="host:port (default: candidates)")
    args = ap.parse_args()

    if args.targets:
        targets = []
        for t in args.targets:
            host, _, port = t.rpartition(":")
            targets.append((host, int(port)))
    else:
        targets = CANDIDATES

    working, logged = [], []
    for host, port in targets:
        r = probe(host, port, args.call, args.seconds)
        if not r["connect"]:
            status = "DEAD "
        elif r["spots"]:
            status = "WORKS"
            working.append(r)
        elif r["login"]:
            status = "LOGIN"
            logged.append(r)
        else:
            status = "CONN "
        print(f"{status} {host}:{port}")
        if r["error"]:
            print(f"        error: {r['error']}")
        if r["reply"]:
            print(f"        reply: {r['reply']}")
        if r["sample"]:
            print(f"        spot : {r['sample']}")
        sys.stdout.flush()

    print("\nDelivered spots:")
    for r in working:
        print(f"  {r['host']}:{r['port']}  {r['spots']} spots")
    print("\nLogged in but quiet:")
    for r in logged:
        print(f"  {r['host']}:{r['port']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
