#!/usr/bin/env python3
"""Measure WebDAV download speed outside SpeedyNote.

Purpose (see 进度.txt TODO P0): decide whether a slow PDF download is the
network/provider or the client. This script uses curl with the same credentials
as the app, lists //pdfs, picks the largest PDF and downloads it to /dev/null
while timing the transfer. If curl is as slow as the app, do NOT add Range
segmentation -- the bottleneck is upstream, not our code.

Usage:
    python3 tools/webdav_speedtest.py
    python3 tools/webdav_speedtest.py --settings /path/to/webdav_settings.json
    python3 tools/webdav_speedtest.py --url https://dav.example/dav/ -u user -p pass

The default settings path is macOS; pass --settings on other platforms or
copy webdav_settings.json from the app data directory first.
"""

import argparse
import base64
import json
import os
import sys
import urllib.parse
import xml.etree.ElementTree as ET
from pathlib import Path

KEY = b"SpeedyNote.WebDAV.v1"


def default_settings_path() -> Path:
    if sys.platform == "darwin":
        return Path.home() / "Library/Application Support/SpeedyNote/App/webdav_settings.json"
    if sys.platform == "win32":
        return Path(os.environ.get("APPDATA", "")) / "SpeedyNote/App/webdav_settings.json"
    return Path.home() / ".local/share/SpeedyNote/App/webdav_settings.json"


def deobfuscate(stored: str) -> str:
    data = bytearray(base64.b64decode(stored.encode("ascii")))
    for i in range(len(data)):
        data[i] ^= KEY[i % len(KEY)]
    return data.decode("utf-8", errors="replace")


def load_settings(path: Path):
    obj = json.loads(path.read_text(encoding="utf-8"))
    base = obj.get("baseUrl") or obj.get("base_url") or obj.get("url")
    if not base:
        raise ValueError(f"No base URL in {path}")
    if not base.endswith("/"):
        base += "/"
    user = obj.get("username", "")
    password = obj.get("password", "")
    save_password = obj.get("save_password", obj.get("savePassword", True))
    if save_password and password:
        password = deobfuscate(password)
    return base, user, password


def curl(args, quiet=False):
    import subprocess

    cmd = ["curl", "--silent", "--show-error", "--location"] + args
    if not quiet:
        print("+ " + " ".join(cmd[:6]) + (" ..." if len(cmd) > 6 else ""), file=sys.stderr)
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or f"curl exited {result.returncode}")
    return result.stdout


def list_pdfs(base: str, user: str, password: str):
    url = base + "pdfs/"
    auth = ["--user", f"{user}:{password}", "--basic"]
    xml_text = curl(auth + ["-X", "PROPFIND", "-H", "Depth: 1", url])
    root = ET.fromstring(xml_text)
    results = []
    for response in root.iter():
        if not response.tag.endswith("response"):
            continue
        href = ""
        size = 0
        for child in response.iter():
            if child.tag.endswith("href"):
                href = child.text or ""
            elif child.tag.endswith("getcontentlength"):
                try:
                    size = int(child.text or "0")
                except ValueError:
                    size = 0
        if "/pdfs/" in href and not href.endswith("/") and size > 0:
            results.append((size, urllib.parse.unquote(href)))
    results.sort(reverse=True)
    return results


def download_one(base: str, user: str, password: str, href: str):
    # Prefer the href reported by the server (handles redirects/prefixes).
    url = urllib.parse.urljoin(base, href)
    auth = ["--user", f"{user}:{password}", "--basic"]
    fmt = "%{http_code} %{size_download} %{speed_download} %{time_total}"
    out = curl(auth + ["--output", os.devnull, "--write-out", fmt, url], quiet=True)
    code, size, speed, seconds = out.split()
    return int(code), int(size), float(speed), float(seconds)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--settings", type=Path, default=default_settings_path())
    parser.add_argument("--url", help="Override base URL from settings")
    parser.add_argument("-u", "--user", help="Override username")
    parser.add_argument("-p", "--password", help="Override password")
    parser.add_argument("--name", help="Only test this remote name under pdfs/")
    parser.add_argument("--repeat", type=int, default=1, help="Repeat the download N times")
    args = parser.parse_args()

    if args.url:
        base = args.url.rstrip("/") + "/"
        user, password = args.user or "", args.password or ""
    else:
        base, user, password = load_settings(args.settings)
        user = args.user or user
        password = args.password or password

    print(f"Server: {base}  user: {user or '(empty)'}")
    pdfs = list_pdfs(base, user, password)
    if not pdfs:
        print("No non-empty PDFs found under pdfs/.")
        return 1

    if args.name:
        matches = [(size, href) for size, href in pdfs if args.name in href]
        if not matches:
            print(f"No PDF matching {args.name!r}")
            return 1
        chosen = matches[0]
    else:
        chosen = pdfs[0]
    size, href = chosen
    print(f"Testing largest match: {href} ({size / 1048576:.1f} MiB)")

    for i in range(args.repeat):
        code, received, speed, seconds = download_one(base, user, password, href)
        print(f"run {i + 1}: HTTP {code}, {received / 1048576:.2f} MiB in "
              f"{seconds:.2f}s = {speed / 1048576:.2f} MiB/s "
              f"({speed * 8 / 1e6:.1f} Mbit/s)")
        if code != 200 or received != size:
            print("WARNING: status/size mismatch; check the URL or authentication.")

    print("\nInterpretation:")
    print("  curl ≈ SpeedyNote  -> provider/home uplink is the limit; no Range patch.")
    print("  curl » SpeedyNote  -> client is the limit; consider Range chunking.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
