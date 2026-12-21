#!/usr/bin/python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Temporary SPEARKA Chrome native messaging host and launcher helper (Linux).

The launcher snapshots this file into an owner-only, unmounted runtime
directory. Chrome never executes code from the live model-writable checkout.
The registry contains routing metadata, never a WebSocket secret.
"""
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import time

NAME = "ch.spearka.chrome"
ORIGIN = "chrome-extension://iphfnodckehefkbbogbehalibopiehml/"
ROUTE = re.compile(r"session-([0-9a-f]{32})")
PAIR = re.compile(r"pair-[a-z0-9_]{8}-[0-9a-f]{32}")
CID = re.compile(r"[0-9a-f]{64}")
ADDRESS = re.compile(r"ws://127\.0\.0\.1:([1-9][0-9]{0,4})/extension/[0-9a-f]{64}")
HELPER = "/run/spearka-browser/show_pairing.py"
REQUEST_TITLE = "Connect to SPEARKA"


def private_dir(path):
    path.mkdir(mode=0o700, parents=True, exist_ok=True)
    info = path.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) != 0o700:
        raise ValueError("unsafe private directory")
    return path


def runtime():
    # Derive the same location in the launcher and the installed snapshot.
    # Do not depend on Chrome inheriting the launcher's environment.
    user_runtime = Path("/run/user") / str(os.getuid())
    try:
        st = user_runtime.lstat()
        if stat.S_ISDIR(st.st_mode) and st.st_uid == os.getuid() and stat.S_IMODE(st.st_mode) == 0o700:
            return private_dir(user_runtime / "spearka-chrome-native")
    except FileNotFoundError:
        pass
    return private_dir(Path("/tmp") / ("spearka-chrome-native-" + str(os.getuid())))


def atomic(path, content, mode=0o600):
    fd, temp = tempfile.mkstemp(prefix=".spearka-", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as out:
            os.fchmod(out.fileno(), mode)
            out.write(content)
        os.replace(temp, path)
    finally:
        try:
            os.unlink(temp)
        except FileNotFoundError:
            pass


@contextlib.contextmanager
def locked(root):
    fd = os.open(root / ".lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        yield
    finally:
        os.close(fd)


def proc_start(pid):
    try:
        # /proc stat field 22, after the parenthesized process name.
        return Path("/proc", str(pid), "stat").read_text().rsplit(")", 1)[1].split()[19]
    except (OSError, IndexError):
        return None


def read_session(folder):
    if not ROUTE.fullmatch(folder.name) or folder.is_symlink():
        return None
    try:
        info = folder.lstat()
        if info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) != 0o700:
            return None
        data = json.loads((folder / "session.json").read_text())
        if not isinstance(data["pid"], int) or data["pid"] <= 0:
            return None
        if proc_start(data["pid"]) != data["start"]:
            return None
        return data
    except (OSError, ValueError, KeyError, TypeError):
        return None


def active_sessions(root):
    result = []
    for folder in root.glob("session-*"):
        if not ROUTE.fullmatch(folder.name) or not folder.is_dir() or folder.is_symlink():
            continue
        if read_session(folder):
            result.append(folder)
        else:
            shutil.rmtree(folder)
    return result


def manifest_paths():
    config = Path.home() / ".config"
    # The fixed default requested by the operator. Also honor a custom
    # Chrome configuration root when it is explicitly configured.
    roots = {config}
    if os.environ.get("XDG_CONFIG_HOME"):
        roots.add(Path(os.environ["XDG_CONFIG_HOME"]))
    for root in roots:
        yield root / "google-chrome" / "NativeMessagingHosts" / (NAME + ".json")
        if (root / "chromium").is_dir() or shutil.which("chromium") or shutil.which("chromium-browser"):
            yield root / "chromium" / "NativeMessagingHosts" / (NAME + ".json")


def manifest(root):
    return {"name": NAME, "description": "SPEARKA Chrome temporary pairing",
            "path": str(root / "native-host.py"), "type": "stdio",
            "allowed_origins": [ORIGIN]}


def owned_manifest(path, root):
    try:
        if path.is_symlink():
            return False
        st = path.lstat()
        if not stat.S_ISREG(st.st_mode) or st.st_uid != os.getuid():
            return False
        old = json.loads(path.read_text())
        return (old.get("name") == NAME and old.get("type") == "stdio"
                and old.get("allowed_origins") == [ORIGIN]
                and old.get("path") == str(root / "native-host.py"))
    except (OSError, ValueError, AttributeError):
        return False


def remove_manifests(root):
    for path in manifest_paths():
        if owned_manifest(path, root):
            path.unlink(missing_ok=True)


def register(root, pid, container_name, bind_sources):
    start = proc_start(pid)
    if not start or not re.fullmatch(r"[A-Za-z0-9_.-]+", container_name):
        raise ValueError("invalid launcher")
    # The native program/registry must not be writable/readable via a host
    # tree mounted in the container, including / or the runtime parent.
    for source in bind_sources:
        mount = Path(source).resolve()
        if mount == root or mount in root.parents or root in mount.parents:
            raise ValueError("runtime overlaps a container bind")
    with locked(root):
        active = active_sessions(root)
        if not active:
            remove_manifests(root)
        paths = list(manifest_paths())
        for path in paths:
            resolved = path.resolve()
            if any(Path(source).resolve() == resolved or
                   Path(source).resolve() in resolved.parents for source in bind_sources):
                raise ValueError("native manifest overlaps a container bind")
            if os.path.lexists(path) and not owned_manifest(path, root):
                raise ValueError("native host name already used")
        folder = root / ("session-" + secrets.token_hex(16))
        folder.mkdir(mode=0o700)
        try:
            # A snapshot, not a symlink to the checkout. Keep the same
            # helper for all concurrent launchers; update after the last.
            if not active:
                atomic(root / "native-host.py", Path(__file__).read_bytes(), 0o700)
            atomic(folder / "session.json", json.dumps(
                {"pid": pid, "start": start, "name": container_name}).encode())
            for path in paths:
                path.parent.mkdir(parents=True, exist_ok=True)
                atomic(path, json.dumps(manifest(root)).encode())
        except BaseException:
            shutil.rmtree(folder)
            if not active:
                remove_manifests(root)
                (root / "native-host.py").unlink(missing_ok=True)
            raise
        return folder


def unregister(root, folder):
    with locked(root):
        if folder.parent == root and ROUTE.fullmatch(folder.name) and not folder.is_symlink():
            shutil.rmtree(folder, ignore_errors=True)
        if not active_sessions(root):
            remove_manifests(root)
            (root / "native-host.py").unlink(missing_ok=True)


def container_id(folder):
    data = read_session(folder)
    if not data:
        return None
    try:
        cid = (folder / "cid").read_text().strip()
    except OSError:
        return None
    return cid if CID.fullmatch(cid) else None


def docker_request(cid, *args):
    if not CID.fullmatch(cid):
        return None
    try:
        result = subprocess.run(
            ["docker", "exec", cid, "/usr/bin/python3", "-I", HELPER, *args],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, timeout=5, check=False)
        if result.returncode == 0 and len(result.stdout) <= 8192:
            return result.stdout.decode("ascii").strip()
    except (OSError, subprocess.SubprocessError, UnicodeError):
        pass
    return None


def browser_process():
    # Only running Chrome/Chromium browser processes owned by the launcher
    # user; start_browser starts one when there is none.
    if not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        return None
    candidates = []
    for proc in Path("/proc").iterdir():
        if not proc.name.isdigit():
            continue
        try:
            if proc.stat().st_uid != os.getuid():
                continue
            exe = Path(os.readlink(proc / "exe"))
            if exe.name not in ("chrome", "chromium", "chromium-browser"):
                continue
            argv = (proc / "cmdline").read_bytes().decode("utf-8", "replace").split("\0")
            # Chrome rewrites the command line of its helper processes into
            # one string: their --type= is then inside the first word.
            if any(arg.startswith("--type=") or " --type=" in arg for arg in argv):
                continue
            flags = [arg for arg in argv[1:] if arg.startswith(("--user-data-dir=", "--profile-directory="))]
            candidates.append((exe.name != "chrome", int(proc.name), str(exe), flags, proc_start(int(proc.name))))
        except OSError:
            continue
    if not candidates:
        return None
    return sorted(candidates)[0]


def start_browser(url):
    # SPEARKA needs the user's Chrome: start it on their display when it is
    # not running, with their default profile and its SPEARKA Chrome.
    if not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        return False
    for name in ("google-chrome", "google-chrome-stable", "chromium", "chromium-browser"):
        exe = shutil.which(name)
        if not exe:
            continue
        try:
            subprocess.Popen([exe, url], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, start_new_session=True)
            return True
        except OSError:
            continue
    return False


def gnome_windows(method, *args):
    # GNOME on Wayland refuses Chrome's own request to come to the front:
    # the Window Calls extension of GNOME Shell does it over D-Bus.
    try:
        result = subprocess.run(
            ["gdbus", "call", "--session", "--dest", "org.gnome.Shell",
             "--object-path", "/org/gnome/Shell/Extensions/Windows",
             "--method", "org.gnome.Shell.Extensions.Windows." + method, *args],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            timeout=3, check=False)
    except (OSError, subprocess.SubprocessError):
        return None
    if result.returncode != 0:
        return None
    return result.stdout.decode("utf-8", "replace").strip()


def window_list():
    out = gnome_windows("List")
    if not out or not out.startswith("('") or not out.endswith("',)"):
        return []
    try:
        windows = json.loads(re.sub(r"\\(.)", r"\1", out[2:-3]))
    except ValueError:
        return []
    return windows if isinstance(windows, list) else []


def focus_browser(title):
    # The browser window showing the tab SPEARKA works in: its title starts
    # with the tab's title. The window title follows the tab a moment later.
    browser = browser_process()
    if browser is None:
        return False
    pid = browser[1]
    for _ in range(5):
        windows = [w for w in window_list() if isinstance(w, dict) and w.get("pid") == pid
                   and str(w.get("wm_class", "")).lower() in ("google-chrome", "chromium", "chromium-browser")]
        chosen = [w for w in windows if title and str(w.get("title", "")).startswith(title)]
        if chosen or (windows and not title):
            break
        time.sleep(0.2)
    if not chosen:
        chosen = windows
    if not chosen or not isinstance(chosen[0].get("id"), int):
        return False
    return gnome_windows("Activate", str(chosen[0]["id"])) is not None


def open_request(route):
    # This URL contains routing metadata only. No WebSocket address/token
    # is passed to Chrome in its argv, URL history or desktop launcher.
    url = ORIGIN + "connect.html?request=" + route
    browser = browser_process()
    if browser is None:
        return start_browser(url)
    _, pid, exe, flags, start = browser
    if not start or proc_start(pid) != start:
        return False
    try:
        child = subprocess.Popen([exe, *flags, url], stdin=subprocess.DEVNULL,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                 start_new_session=True)
        try:
            opened = child.wait(timeout=4) == 0
        except subprocess.TimeoutExpired:
            # Don't kill a browser if the existing process took over the
            # launch. Leave manual pairing available.
            return False
    except OSError:
        return False
    if opened:
        raise_request_window()
    return opened


def raise_request_window():
    # A running Chrome opens the request in a tab of its window without
    # raising it, and the approval waits behind other windows. The title
    # follows the new tab a moment after the launch.
    for _ in range(10):
        if focus_browser(REQUEST_TITLE):
            return True
        time.sleep(0.3)
    return False


def watch(root, folder):
    shown = set()
    while read_session(folder):
        cid = container_id(folder)
        if cid:
            pending = docker_request(cid, "--list-requests")
            if pending is not None:
                requests = {r for r in pending.splitlines() if PAIR.fullmatch(r)}
                shown.intersection_update(requests)
                for request in sorted(requests - shown):
                    if open_request(folder.name + "." + request):
                        shown.add(request)
        time.sleep(2.0)
    unregister(root, folder)


def route_request(root, request):
    # The extension cannot supply a container name, command or path.
    if not isinstance(request, str) or request.count(".") != 1:
        return None
    session, pair = request.split(".")
    if not ROUTE.fullmatch(session) or not PAIR.fullmatch(pair):
        return None
    with locked(root):
        cid = container_id(root / session)
    return (cid, pair) if cid else None


def claim(root, request):
    route = route_request(root, request)
    if not route:
        return None
    value = docker_request(route[0], "--read-request", route[1])
    match = ADDRESS.fullmatch(value or "")
    return value if match and int(match.group(1)) <= 65535 else None


def reply(root, data):
    if isinstance(data, dict) and data.get("action") == "focus" and set(data) == {"action", "title"}:
        title = data["title"]
        if isinstance(title, str) and len(title) <= 1024:
            return {"focused": focus_browser(title)}
        return {"focused": False}
    if not isinstance(data, dict) or set(data) != {"request", "action"}:
        return {"error": "SPEARKA pairing unavailable"}
    if data["action"] == "ready":
        route = route_request(root, data["request"])
        if route and docker_request(route[0], "--mark-automatic", route[1]) is not None:
            return {"ready": True}
    elif data["action"] == "claim":
        value = claim(root, data["request"])
        if value:
            return {"address": value}
    return {"error": "SPEARKA pairing unavailable"}


def native(root, origin):
    if origin != ORIGIN:
        return
    header = sys.stdin.buffer.read(4)
    if len(header) != 4:
        return
    size = struct.unpack("=I", header)[0]
    if size == 0 or size > 4096:
        return
    try:
        data = json.loads(sys.stdin.buffer.read(size))
        response = reply(root, data)
    except (OSError, ValueError, KeyError, TypeError):
        response = {"error": "SPEARKA pairing unavailable"}
    message = json.dumps(response).encode()
    sys.stdout.buffer.write(struct.pack("=I", len(message)) + message)
    sys.stdout.buffer.flush()


def main():
    args = sys.argv[1:]
    try:
        root = runtime()
        if args and args[0].startswith("chrome-extension://"):
            native(root, args[0])
        elif len(args) >= 3 and args[0] == "register":
            print(register(root, int(args[1]), args[2], args[3:]))
        elif len(args) == 2 and args[0] in ("watch", "cleanup"):
            folder = Path(args[1])
            if folder.parent != root or not ROUTE.fullmatch(folder.name):
                raise ValueError("invalid registration")
            if args[0] == "watch":
                watch(root, folder)
            else:
                unregister(root, folder)
        else:
            return 1
    except (OSError, ValueError, subprocess.SubprocessError):
        # No tracebacks, request addresses or native protocol contents.
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
