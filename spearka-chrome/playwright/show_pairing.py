#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Operator-only pairing display; use from a local docker exec -it.

Never invoke through a model tool or forward the address to chat/logs.
"""
import os
from pathlib import Path
import re
import stat
import sys

REQUESTS = Path("/run/spearka-browser/requests")
ENDPOINT = re.compile(r"ws://127\.0\.0\.1:([1-9][0-9]{0,4})/extension/[0-9a-f]{64}\n?")


def read_pairing(file):
    """Read a private address and public generation from the same open file."""
    try:
        directory = file.parent.lstat()
        if (not stat.S_ISDIR(directory.st_mode) or
                directory.st_uid != os.geteuid() or
                stat.S_IMODE(directory.st_mode) != 0o700):
            return None
        fd = os.open(file, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        try:
            info = os.fstat(fd)
            if (not stat.S_ISREG(info.st_mode) or
                    info.st_uid != os.geteuid() or
                    stat.S_IMODE(info.st_mode) != 0o600):
                return None
            value = os.read(fd, 256).decode("ascii")
            final = os.fstat(fd)
            if final.st_mtime_ns != info.st_mtime_ns or final.st_size != info.st_size:
                return None
        finally:
            os.close(fd)
        match = ENDPOINT.fullmatch(value)
        if match and int(match.group(1)) <= 65535:
            generation = f"{info.st_ino:016x}{info.st_mtime_ns:016x}"
            return value.strip(), generation
    except (OSError, UnicodeError):
        pass
    return None


def read_address(file):
    result = read_pairing(file)
    return result[0] if result else None


def pairing_message(value):
    return ("\nSPEARKA Chrome: approve this browser session in the extension.\n"
            "Open Connect to SPEARKA and paste the one-use address:\n"
            + value + "\nSelect tabs, then Allow. Do not paste the address into chat.\n")


PAIR_DIR = re.compile(r"pair-[a-z0-9_]{8}")
PAIR_ID = re.compile(r"(pair-[a-z0-9_]{8})-([0-9a-f]{32})")


def pending_requests():
    for directory in sorted(REQUESTS.glob("pair-*")):
        if not PAIR_DIR.fullmatch(directory.name):
            continue
        result = read_pairing(directory / "pairing.txt")
        if result:
            yield directory.name + "-" + result[1]


def native_request(args):
    """Private docker-exec interface; only the controller tree is visible here.

    List and mark never print addresses. Read accepts exactly one pending
    request and returns its address only through the private exec pipe.
    """
    if args == ["--list-requests"]:
        for request in pending_requests():
            print(request)
        return True
    if (len(args) != 2 or args[0] not in ("--read-request", "--mark-automatic")
            or not PAIR_ID.fullmatch(args[1])):
        return False
    request = PAIR_ID.fullmatch(args[1])
    directory = REQUESTS / request.group(1)
    result = read_pairing(directory / "pairing.txt")
    if not result or result[1] != request.group(2):
        return False
    if args[0] == "--read-request":
        print(result[0])
    else:
        try:
            fd = os.open(directory / ("automatic-" + result[1]), os.O_WRONLY | os.O_CREAT |
                         os.O_EXCL | os.O_NOFOLLOW, 0o600)
            os.close(fd)
        except FileExistsError:
            pass
        except OSError:
            return False
    return True


def main():
    if len(sys.argv) > 1:
        if not native_request(sys.argv[1:]):
            raise SystemExit(1)
        return
    if not sys.stdin.isatty() or not sys.stdout.isatty():
        raise SystemExit("Use an operator terminal (docker exec -it), not a pipe.")
    pending = []
    for file in sorted(REQUESTS.glob("pair-*/pairing.txt")):
        value = read_address(file)
        if value:
            pending.append((file, value))
    if not pending:
        raise SystemExit("No pending SPEARKA Chrome pairing. Ask SPEARKA to use the browser first.")
    if len(pending) != 1:
        raise SystemExit("Several pairings are pending. Keep only the session you intend to approve.")
    print(pairing_message(pending[0][1]), end="")


if __name__ == "__main__":
    main()