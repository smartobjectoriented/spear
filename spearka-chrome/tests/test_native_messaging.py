#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Offline regression tests for temporary native messaging and request routing."""
import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from host import native_messaging as nm


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


pairing = load_module("test_pairing", ROOT / "playwright/show_pairing.py")
PAIR = "pair-abcdefgh-" + "1" * 32
ADDRESS = "ws://127.0.0.1:12345/extension/" + "a" * 64


class TestNativeRegistry(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name) / "runtime"
        self.root.mkdir(mode=0o700)
        self.manifests = [
            Path(self.temp.name) / name / "NativeMessagingHosts" / (nm.NAME + ".json")
            for name in ("google-chrome", "chromium")
        ]
        self.starts = {101: "123", 102: "456"}
        patches = [
            mock.patch.object(nm, "manifest_paths", return_value=self.manifests),
            mock.patch.object(nm, "proc_start", side_effect=lambda pid: self.starts.get(pid)),
        ]
        for patch in patches:
            patch.start()
            self.addCleanup(patch.stop)

    def register(self, pid, cid):
        folder = nm.register(self.root, pid, "spearka-test-" + str(pid), [])
        (folder / "cid").write_text(cid)
        return folder

    def test_two_launchers_share_manifest_until_last_exit(self):
        a = self.register(101, "a" * 64)
        b = self.register(102, "b" * 64)
        for path in self.manifests:
            value = json.loads(path.read_text())
            self.assertEqual(value["allowed_origins"], [nm.ORIGIN])
            self.assertEqual(value["path"], str(self.root / "native-host.py"))
        nm.unregister(self.root, a)
        self.assertTrue(all(path.exists() for path in self.manifests))
        self.assertTrue(b.exists())
        nm.unregister(self.root, b)
        self.assertFalse(any(path.exists() for path in self.manifests))
        self.assertFalse((self.root / "native-host.py").exists())

    def test_stale_launcher_replaced(self):
        a = self.register(101, "a" * 64)
        self.starts[101] = "reused-pid"
        b = self.register(102, "b" * 64)
        self.assertFalse(a.exists())
        self.assertTrue(b.exists())
        self.assertTrue(all(path.exists() for path in self.manifests))

    def test_routing_and_ready_never_disclose_address(self):
        a = self.register(101, "a" * 64)
        b = self.register(102, "b" * 64)
        with mock.patch.object(nm, "docker_request", side_effect=["", ADDRESS, ADDRESS]) as call:
            self.assertEqual(nm.reply(self.root, {
                "action": "ready", "request": a.name + "." + PAIR}), {"ready": True})
            self.assertEqual(nm.reply(self.root, {
                "action": "claim", "request": b.name + "." + PAIR}), {"address": ADDRESS})
            self.assertEqual(nm.reply(self.root, {
                "action": "claim", "request": a.name + "." + PAIR}), {"address": ADDRESS})
            self.assertEqual(call.call_args_list, [
                mock.call("a" * 64, "--mark-automatic", PAIR),
                mock.call("b" * 64, "--read-request", PAIR),
                mock.call("a" * 64, "--read-request", PAIR),
            ])

    def test_invalid_and_dead_routes_fail_closed(self):
        a = self.register(101, "a" * 64)
        with mock.patch.object(nm, "docker_request") as call:
            for request in ("../" + PAIR, a.name + "." + PAIR + "/x",
                            "session-" + "c" * 32 + "." + PAIR):
                self.assertIn("error", nm.reply(self.root, {
                    "action": "claim", "request": request}))
            self.starts.pop(101)
            self.assertIn("error", nm.reply(self.root, {
                "action": "claim", "request": a.name + "." + PAIR}))
            call.assert_not_called()

    def test_foreign_manifest_and_mounted_runtime_refused(self):
        path = self.manifests[0]
        path.parent.mkdir(parents=True)
        path.write_text('{"name": "some.other.host"}')
        with self.assertRaises(ValueError):
            nm.register(self.root, 101, "spearka-test", [])
        self.assertEqual(path.read_text(), '{"name": "some.other.host"}')
        path.unlink()
        with self.assertRaises(ValueError):
            nm.register(self.root, 101, "spearka-test", [str(self.root.parent)])

    def test_native_wire_and_origin(self):
        data = json.dumps({"action": "claim", "request": "test"}).encode()
        for origin in ("chrome-extension://another/", nm.ORIGIN):
            incoming = io.BytesIO(struct.pack("=I", len(data)) + data)
            outgoing = io.BytesIO()
            with mock.patch.object(sys, "stdin", SimpleNamespace(buffer=incoming)), \
                    mock.patch.object(sys, "stdout", SimpleNamespace(buffer=outgoing)), \
                    mock.patch.object(nm, "reply", return_value={"address": ADDRESS}) as reply:
                nm.native(self.root, origin)
            if origin != nm.ORIGIN:
                reply.assert_not_called()
                self.assertEqual(outgoing.getvalue(), b"")
            else:
                size = struct.unpack("=I", outgoing.getvalue()[:4])[0]
                self.assertEqual(size, len(outgoing.getvalue()) - 4)
                self.assertEqual(json.loads(outgoing.getvalue()[4:]), {"address": ADDRESS})

    def test_open_page_contains_only_public_request(self):
        route = "session-" + "a" * 32 + "." + PAIR
        with mock.patch.object(nm, "browser_process", return_value=(False, 101, "/opt/google/chrome/chrome", [], "123")), \
                mock.patch.object(nm, "raise_request_window") as raised, \
                mock.patch.object(nm.subprocess, "Popen") as popen:
            popen.return_value.wait.return_value = 0
            self.assertTrue(nm.open_request(route))
            raised.assert_called_once()
            argv = popen.call_args.args[0]
            self.assertEqual(argv[-1], nm.ORIGIN + "connect.html?request=" + route)
            self.assertNotIn("ws://", " ".join(argv))
        with mock.patch.object(nm, "browser_process", return_value=None), \
                mock.patch.dict(nm.os.environ, {"DISPLAY": ":0"}), \
                mock.patch.object(nm.shutil, "which", return_value="/usr/bin/google-chrome"), \
                mock.patch.object(nm.subprocess, "Popen") as popen:
            self.assertTrue(nm.open_request(route))
            self.assertEqual(popen.call_args.args[0],
                             ["/usr/bin/google-chrome", nm.ORIGIN + "connect.html?request=" + route])
        with mock.patch.object(nm, "browser_process", return_value=None), \
                mock.patch.dict(nm.os.environ, {}, clear=True), \
                mock.patch.object(nm.subprocess, "Popen") as popen:
            self.assertFalse(nm.open_request(route))
            popen.assert_not_called()


class TestPendingRequests(unittest.TestCase):
    def test_public_list_ready_and_stale_generation(self):
        with tempfile.TemporaryDirectory() as temp, \
                mock.patch.object(pairing, "REQUESTS", Path(temp)):
            folder = Path(temp) / "pair-abcdefgh"
            folder.mkdir(mode=0o700)
            file = folder / "pairing.txt"
            file.write_text(ADDRESS + "\n")
            file.chmod(0o600)
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertTrue(pairing.native_request(["--list-requests"]))
            request = out.getvalue().strip()
            self.assertRegex(request, r"^pair-abcdefgh-[0-9a-f]{32}$")
            self.assertNotIn(ADDRESS, out.getvalue())
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertTrue(pairing.native_request(["--mark-automatic", request]))
            self.assertEqual(out.getvalue(), "")
            self.assertTrue((folder / ("automatic-" + request.rsplit("-", 1)[1])).exists())
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertTrue(pairing.native_request(["--read-request", request]))
            self.assertEqual(out.getvalue().strip(), ADDRESS)
            info = file.stat()
            os.utime(file, ns=(info.st_atime_ns, info.st_mtime_ns + 1_000_000))
            self.assertFalse(pairing.native_request(["--read-request", request]))
            self.assertNotEqual(list(pairing.pending_requests())[0], request)
            file.chmod(0o644)
            self.assertEqual(list(pairing.pending_requests()), [])


class TestFocus(unittest.TestCase):
    def test_window_list_reads_gdbus_text(self):
        windows = [{"id": 7, "pid": 3, "wm_class": "google-chrome", "title": "d\u2019admin \"x\" it's"}]
        text = json.dumps(windows, ensure_ascii=False).replace("\\", "\\\\").replace("'", "\\'")
        with mock.patch.object(nm, "gnome_windows", return_value="('" + text + "',)"):
            self.assertEqual(nm.window_list(), windows)
        with mock.patch.object(nm, "gnome_windows", return_value=None):
            self.assertEqual(nm.window_list(), [])

    def test_focus_raises_the_window_of_the_tab(self):
        windows = [{"id": 1, "pid": 3, "wm_class": "chrome-app-Default", "title": "Teams"},
                   {"id": 2, "pid": 3, "wm_class": "google-chrome", "title": "Other - Google Chrome"},
                   {"id": 4, "pid": 3, "wm_class": "google-chrome", "title": "Admin - Google Chrome"}]
        with mock.patch.object(nm, "browser_process", return_value=(False, 3, "chrome", [], 1)), \
                mock.patch.object(nm, "window_list", return_value=windows), \
                mock.patch.object(nm, "gnome_windows", return_value="()") as call:
            self.assertEqual(nm.reply(Path("/nonexistent"), {"action": "focus", "title": "Admin"}),
                             {"focused": True})
            call.assert_called_once_with("Activate", "4")

    def test_focus_refuses_other_fields(self):
        with mock.patch.object(nm, "focus_browser") as focus:
            self.assertEqual(nm.reply(Path("/x"), {"action": "focus", "title": 3}), {"focused": False})
            self.assertIn("error", nm.reply(Path("/x"), {"action": "focus", "title": "a", "request": "b"}))
            focus.assert_not_called()


if __name__ == "__main__":
    unittest.main()
