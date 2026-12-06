#!/usr/bin/env python3
"""Transfer a private gallery over SSH to the ACAP application's own directory.

Uses the operating system's OpenSSH client and its normal host-key and password
prompts. It does not accept a password argument or write credentials to disk.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import subprocess

from enroll import load_gallery, MAX_GALLERY_BYTES

APP_NAME = "face_recognition"
REMOTE_INSTALL = (
    "set -eu; "
    "cd /usr/local/packages/face_recognition; "
    "test -d localdata; "
    "umask 077; "
    "trap 'rm -f localdata/gallery.upload' EXIT HUP INT TERM; "
    "cat > localdata/gallery.upload; "
    "mv -f localdata/gallery.upload localdata/gallery.json"
)


def host_value(value: str) -> str:
    if len(value) > 253 or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.-]*", value):
        raise argparse.ArgumentTypeError("Use an IPv4 address or DNS host name, without a URL.")
    return value


def user_value(value: str) -> str:
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_-]{0,63}", value):
        raise argparse.ArgumentTypeError("Invalid SSH account name.")
    return value


def read_gallery(path: Path) -> bytes:
    if not path.is_file() or path.stat().st_size > MAX_GALLERY_BYTES:
        raise ValueError("Gallery is missing or exceeds the 16 MiB transfer limit.")
    data = load_gallery(path)
    contents = path.read_bytes()
    if data is None or not data["people"]:
        raise ValueError("Gallery has no enrolled people.")
    return contents


def command(host: str, user: str, port: int) -> list[str]:
    return [
        "ssh", "-p", str(port), "-o", "ConnectTimeout=10",
        f"{user}@{host}", REMOTE_INSTALL,
    ]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=host_value)
    parser.add_argument("--ssh-user", default="acap-face_recognition", type=user_value)
    parser.add_argument("--port", type=int, default=22)
    parser.add_argument("--gallery", type=Path, default=Path("private/gallery.json"))
    parser.add_argument("--dry-run", action="store_true", help="validate and show the destination only")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    try:
        contents = read_gallery(args.gallery)
        if args.dry_run:
            print(f"Valid JSON gallery, {len(contents)} bytes.")
            print(f"Destination: {args.ssh_user}@{args.host}:/usr/local/packages/{APP_NAME}/localdata/gallery.json")
            return 0
        if shutil.which("ssh") is None:
            raise ValueError("OpenSSH client was not found. Install the OpenSSH Client feature first.")
        print("OpenSSH may request host-key verification and the application SSH account password.")
        subprocess.run(command(args.host, args.ssh_user, args.port), input=contents, check=True)
        print("Gallery transferred. Stop and start Face Recognition Lab in the camera Apps page.")
        print("The application validates the gallery before recognizing people.")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Gallery transfer failed: {error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
