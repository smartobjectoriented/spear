#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""spear-chrome client relay.

Runs inside the container. Connects to the pre-existing spear-chrome host
socket (mounted in, owner uid matched) and forwards newline-delimited
JSON-RPC between stdin/stdout. It never spawns a browser, never listens,
and never opens TCP; if the socket is missing or refuses, it fails closed.
"""

import os
import select
import socket
import sys

MAX_LINE = 1024 * 1024


class RelayError(Exception):
    pass


def connect_socket(path):
    if not os.path.exists(path):
        raise RelayError("spear-chrome socket not present: %s" % path)
    if os.path.isdir(path):
        raise RelayError("spear-chrome socket path is a directory")
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        sock.connect(path)
    except OSError as exc:
        sock.close()
        raise RelayError("cannot connect to spear-chrome socket: %s" % exc)
    return sock


def relay(sock, stdin=None, stdout=None):
    """Forward raw bytes; the gateway frames and validates MCP messages."""
    stdin = stdin if stdin is not None else sys.stdin.buffer
    stdout = stdout if stdout is not None else sys.stdout.buffer
    stdin_fd = stdin.fileno()
    try:
        while True:
            ready, _, _ = select.select([stdin_fd, sock], [], [])
            if sock in ready:
                data = sock.recv(MAX_LINE)
                if not data:
                    break
                stdout.write(data)
                stdout.flush()
            if stdin_fd in ready:
                # Do not use buffered readline(): select cannot see data
                # already buffered in Python after reading the first line.
                data = os.read(stdin_fd, MAX_LINE)
                if not data:
                    break
                sock.sendall(data)
    except (OSError, RelayError):
        pass
    finally:
        try:
            sock.close()
        except OSError:
            pass


def main(argv=None):
    argv = argv if argv is not None else sys.argv[1:]
    if len(argv) != 1:
        sys.stderr.write(
            "usage: relay.py /path/to/spear-chrome.sock\n")
        return 2
    try:
        sock = connect_socket(argv[0])
    except RelayError as exc:
        sys.stderr.write("spear-chrome relay: %s\n" % exc)
        return 1
    relay(sock)
    return 0


if __name__ == "__main__":
    sys.exit(main())