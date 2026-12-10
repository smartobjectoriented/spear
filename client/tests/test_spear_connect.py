"""spear-connect, spear-chat-source and the launcher's bind of the SPEAR
checkout: what makes the ChatGPT bridge a feature of the SPEAR image.

spear-connect runs here against the real bridge and a stand-in for
tunnel-client that answers readiness the way the real one does, so that its
lifecycle (start, idempotence, stop, restart) and its handling of secrets are
checked without Docker and without OpenAI.
"""

import http.server
import json
import os
import re
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DOCKER = REPO / "docker"
CONNECT = DOCKER / "spear-connect"
CHAT_SOURCE = DOCKER / "spear-chat-source"
LAUNCHER = REPO / "scripts" / "docker" / "spear"

FAKE_TUNNEL_CLIENT = r'''#!/usr/bin/env python3
import http.server, os, re, sys, threading

args = sys.argv[1:]
config = args[args.index("--config") + 1]
text = open(config).read()
url_file = re.search(r'url_file: "([^"]+)"', text).group(1)
with open(os.environ["FAKE_TUNNEL_ARGV"], "a") as out:
    out.write(" ".join(args) + "\n")

class Health(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200 if self.path == "/readyz" else 404)
        self.end_headers()
    def log_message(self, *a):
        pass

server = http.server.HTTPServer(("127.0.0.1", 0), Health)
with open(url_file, "w") as out:
    out.write("http://127.0.0.1:%d" % server.server_port)
print("fake tunnel-client ready", flush=True)
server.serve_forever()
'''

TOKEN = "tok-" + "7" * 40
KEY = "sk-runtime-" + "9" * 30


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def tool_processes(marker):
    out = subprocess.run(["ps", "-eo", "args"], capture_output=True, text=True).stdout
    return [line for line in out.splitlines() if marker in line and "flock" not in line]


class SpearConnect(unittest.TestCase):

    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="spear-connect-"))
        self.state = self.temp / "state"
        self.run_dir = self.temp / "run"
        self.source = self.temp / "spear"
        bin_dir = self.temp / "bin"

        (self.source / "client" / "cli").mkdir(parents=True)
        (self.source / "client" / "cli" / "chatgpt_bridge.py").write_text("")
        subprocess.run(["git", "init", "-q", str(self.source)], check=True)
        self.state.mkdir()
        bin_dir.mkdir()

        # The bridge itself is the repository's: the snapshot is its client.

        (bin_dir / "spear-chat-source").write_text(
            f"#!/bin/sh\necho {REPO / 'client'}\n")
        (bin_dir / "tunnel-client").write_text(
            FAKE_TUNNEL_CLIENT.replace("/usr/bin/env python3", sys.executable))

        for tool in bin_dir.iterdir():
            tool.chmod(0o755)

        self.argv_log = self.temp / "tunnel-argv"
        self.env = {**os.environ,
                    "PATH": f"{bin_dir}:{os.environ['PATH']}",
                    "SPEAR_SOURCE": str(self.source),
                    "SPEAR_STATE_DIR": str(self.state),
                    "SPEAR_CONNECT_RUN": str(self.run_dir),
                    "SPEAR_BRIDGE_PORT": str(free_port()),
                    "SPEAR_PYTHON": sys.executable,
                    "SPEAR_BRIDGE_TOKEN": TOKEN,
                    "SPEAR_TUNNEL_ID": "tunnel_" + "a" * 32,
                    "CONTROL_PLANE_API_KEY": KEY,
                    "FAKE_TUNNEL_ARGV": str(self.argv_log)}

        for name in ("SPEAR_CONNECT_LOCAL_PROXY", "TUNNEL_CLIENT"):
            self.env.pop(name, None)

        (self.state / "connect").mkdir(mode=0o700)
        (self.state / "connect" / "tunnel.conf").write_text(
            f"TUNNEL_ID={self.env['SPEAR_TUNNEL_ID']}\n")

    def tearDown(self):
        self.connect("stop")
        shutil.rmtree(self.temp, ignore_errors=True)

    def connect(self, *args, env=None):
        return subprocess.run(["bash", str(CONNECT), *args], env=env or self.env,
                              capture_output=True, text=True, timeout=120,
                              stdin=subprocess.DEVNULL)

    def pid(self, name):
        return int((self.run_dir / f"{name}.pid").read_text())

    def keep_the_mode(self):
        return (self.state / "connect" / "mode").read_text()

    def test_start_brings_up_both_and_reports_them_ready(self):
        result = self.connect()

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertRegex(result.stdout, r"bridge\s+ready .* 12 tools")
        self.assertRegex(result.stdout, r"tunnel\s+ready")

    def test_a_second_start_starts_nothing(self):
        self.connect()
        first = (self.pid("bridge"), self.pid("tunnel"))
        again = self.connect("start")

        self.assertEqual(again.returncode, 0, again.stderr)
        self.assertEqual((self.pid("bridge"), self.pid("tunnel")), first)
        self.assertEqual(len(self.argv_log.read_text().splitlines()), 1)

    def test_stop_ends_both_and_releases_their_locks(self):
        self.connect()
        bridge, tunnel = self.pid("bridge"), self.pid("tunnel")
        result = self.connect("stop")

        self.assertEqual(result.returncode, 0, result.stderr)

        for pid in (bridge, tunnel):
            with self.assertRaises(ProcessLookupError):
                os.kill(pid, 0)

        for lock in ("bridge.lock", "tunnel.lock"):
            subprocess.run(["flock", "-n", str(self.state / "connect" / lock), "true"],
                           check=True)

        self.assertNotEqual(self.connect("status").returncode, 0)

    def test_restart_keeps_the_operators_mode(self):
        self.connect("--ask")
        self.connect("restart")
        status = self.connect("status")

        self.assertIn("mode ask", status.stdout)
        self.assertIn("--spear-arg=--ask", " ".join(tool_processes(str(self.source))))

    def test_a_start_asking_another_mode_does_not_change_the_running_one(self):
        self.connect()
        result = self.connect("--auto")

        self.assertIn("restart --auto", result.stdout)
        self.assertIn("mode safe (default)", result.stdout)
        self.assertEqual("safe\n", self.keep_the_mode())

    # ── the permission mode outlives the runtime directory ────────────

    def test_the_default_mode_is_kept_on_a_new_state(self):
        result = self.connect()

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertEqual("safe\n", self.keep_the_mode())
        self.assertIn("mode safe (default)", result.stdout)

    def test_the_chosen_mode_is_kept_and_reaches_the_next_bridge(self):
        for flag, mode in (("--auto", "auto"), ("--ask", "ask"), ("--safe", "safe")):
            with self.subTest(flag=flag):
                self.connect("stop")
                self.connect(flag)

                self.assertEqual(f"{mode}\n", self.keep_the_mode())

        self.connect("stop")
        self.connect("--auto")
        self.connect("restart")
        self.assertIn("--spear-arg=--auto",
                      " ".join(tool_processes(str(self.source))))

    def test_the_kept_mode_survives_a_stop(self):
        self.connect("--auto")
        self.connect("stop")

        self.assertEqual("auto\n", self.keep_the_mode())
        self.assertRegex(self.connect("status").stdout,
                         r"bridge\s+stopped.*mode auto at the next start")

        self.connect("start")
        self.assertIn("--spear-arg=--auto",
                      " ".join(tool_processes(str(self.source))))

    def test_the_mode_outlives_the_loss_of_the_runtime_directory(self):
        # A container restart takes the runtime directory with it, and keeps
        # the state: the next start must give the bridge the mode it had.

        self.connect("--auto")
        self.connect("stop")

        shutil.rmtree(self.run_dir, ignore_errors=True)
        result = self.connect()

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("--spear-arg=--auto",
                      " ".join(tool_processes(str(self.source))))
        self.assertIn("mode auto", result.stdout)
        self.assertEqual("auto\n", self.keep_the_mode())

    def test_a_restart_after_the_runtime_directory_is_lost_keeps_the_mode(self):
        self.connect("--ask")
        self.connect("stop")
        shutil.rmtree(self.run_dir, ignore_errors=True)

        result = self.connect("restart")

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("--spear-arg=--ask",
                      " ".join(tool_processes(str(self.source))))
        self.assertIn("mode ask", result.stdout)

    def test_a_mode_recorded_only_in_the_runtime_directory_is_migrated(self):
        self.connect("--ask")
        self.connect("stop")
        (self.state / "connect" / "mode").unlink()
        shutil.rmtree(self.run_dir, ignore_errors=True)
        self.run_dir.mkdir(mode=0o700)
        (self.run_dir / "mode").write_text("--auto")

        result = self.connect()

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("--spear-arg=--auto",
                      " ".join(tool_processes(str(self.source))))
        self.assertEqual("auto\n", self.keep_the_mode())

    def test_a_legacy_mode_survives_a_restart_that_deletes_the_runtime_directory(self):
        # The restart reads the mode before stopping the bridge and deletes
        # the runtime record after: only the migration in between saves it.

        self.connect("--auto")
        self.connect("stop")
        (self.state / "connect" / "mode").unlink()
        shutil.rmtree(self.run_dir, ignore_errors=True)
        self.run_dir.mkdir(mode=0o700)
        (self.run_dir / "mode").write_text("--auto")

        result = self.connect("restart")

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("--spear-arg=--auto",
                      " ".join(tool_processes(str(self.source))))
        self.assertIn("mode auto", result.stdout)
        self.assertEqual("auto\n", self.keep_the_mode())

    def test_a_legacy_mode_survives_a_stop(self):
        self.connect("--ask")
        self.connect("stop")
        (self.state / "connect" / "mode").unlink()
        shutil.rmtree(self.run_dir, ignore_errors=True)
        self.run_dir.mkdir(mode=0o700)
        (self.run_dir / "mode").write_text("--ask")

        result = self.connect("stop")

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertFalse((self.run_dir / "mode").exists())
        self.assertEqual("ask\n", self.keep_the_mode())

    def test_a_legacy_record_that_is_no_mode_stops_without_being_migrated(self):
        # stop must not fail on a corrupt record nor carry it over: the next
        # start is where mode_wanted rejects it.

        self.connect("stop")
        shutil.rmtree(self.run_dir, ignore_errors=True)
        self.run_dir.mkdir(mode=0o700)
        (self.run_dir / "mode").write_text("--auto --ask")

        result = self.connect("stop")

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertFalse((self.state / "connect" / "mode").exists())

        # The record is again where a start will find it: mode_wanted
        # rejects it rather than falling back to safe.

        (self.run_dir / "mode").write_text("--auto --ask")
        result = self.connect()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a permission mode", result.stderr)

    def test_an_empty_runtime_record_is_the_safe_mode(self):
        self.connect()
        self.connect("stop")
        (self.state / "connect" / "mode").unlink()
        shutil.rmtree(self.run_dir, ignore_errors=True)
        self.run_dir.mkdir(mode=0o700)
        (self.run_dir / "mode").write_text("")

        result = self.connect()

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("mode safe (default)", result.stdout)
        self.assertEqual("safe\n", self.keep_the_mode())

    def test_a_runtime_record_that_is_no_mode_starts_nothing(self):
        self.connect()
        self.connect("stop")
        (self.state / "connect" / "mode").unlink()
        shutil.rmtree(self.run_dir, ignore_errors=True)
        self.run_dir.mkdir(mode=0o700)
        (self.run_dir / "mode").write_text("--auto --ask")

        result = self.connect()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a permission mode", result.stderr)
        self.assertEqual([], tool_processes(str(self.source)))

    def test_an_empty_kept_mode_is_corrupt_and_starts_nothing(self):
        self.connect()
        self.connect("stop")
        (self.state / "connect" / "mode").write_text("")

        result = self.connect()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a permission mode", result.stderr)
        self.assertEqual([], tool_processes(str(self.source)))

    def test_a_kept_mode_that_is_no_mode_starts_nothing(self):
        self.connect()
        self.connect("stop")
        (self.state / "connect" / "mode").write_text("yolo\n")

        result = self.connect()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a permission mode", result.stderr)
        self.assertEqual([], tool_processes(str(self.source)))

    def test_the_status_of_a_bridge_held_elsewhere_names_no_mode_it_cannot_see(self):
        self.connect("--auto")
        self.connect("stop")

        # Another container holds the bridge lock here; no bridge of ours
        # runs, and status may claim nothing about the mode it runs with.

        holder = subprocess.Popen(
            ["flock", "-x", str(self.state / "connect" / "bridge.lock"),
             "sleep", "60"])

        try:
            time.sleep(0.2)
            result = self.connect("status")
        finally:
            holder.kill()
            holder.wait()

        self.assertNotEqual(result.returncode, 0)
        self.assertRegex(result.stdout,
                         r"bridge\s+held by another container.*"
                         r"mode auto at the next start here")

    def test_the_thinking_profile_reaches_the_bridge_and_the_status(self):
        result = self.connect("--thinking", "bounded", "--thinking-budget", "4096")
        bridge = " ".join(tool_processes(str(self.source)))

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("--thinking=bounded --thinking-budget=4096", bridge)
        self.assertRegex(result.stdout,
                         r"thinking\s+bounded, 4096 reasoning tokens per model call")
        self.assertIn("thinking   : bounded, 4096",
                      (self.state / "connect" / "logs" / "bridge.log").read_text())

    def test_the_thinking_profile_outlives_a_restart_and_a_stop(self):
        self.connect("--thinking", "bounded", "--thinking-budget", "4096")
        self.connect("restart")
        self.assertIn("--thinking-budget=4096", " ".join(tool_processes(str(self.source))))

        self.connect("stop")
        self.assertRegex(self.connect("status").stdout,
                         r"thinking\s+bounded, 4096 .*at the next start")
        self.connect("start")
        self.assertIn("--thinking-budget=4096", " ".join(tool_processes(str(self.source))))

    def test_unrestricted_stays_available_and_is_the_default(self):
        self.connect()
        self.assertRegex(self.connect("status").stdout, r"thinking\s+unrestricted")

        self.connect("restart", "--thinking", "bounded", "--thinking-budget", "4096")
        self.connect("restart", "--thinking", "unrestricted")
        bridge = " ".join(tool_processes(str(self.source)))

        self.assertIn("--thinking=unrestricted", bridge)
        self.assertNotIn("--thinking-budget", bridge)
        self.assertEqual("unrestricted\n",
                         (self.state / "connect" / "thinking").read_text())

    def test_a_profile_that_does_not_hold_starts_nothing(self):
        for args in (("--thinking", "bounded"), ("--thinking", "unrestricted",
                                                 "--thinking-budget", "4096"),
                     ("--thinking-budget", "4096"), ("--thinking", "maximal"),
                     ("--thinking", "bounded", "--thinking-budget", "lots")):
            with self.subTest(args=args):
                result = self.connect(*args)

                self.assertNotEqual(result.returncode, 0)
                self.assertIn("thinking", result.stderr)
                self.assertEqual([], tool_processes(str(self.source)))

    def test_an_empty_kept_profile_is_corrupt_and_starts_nothing(self):
        self.connect("--thinking", "bounded", "--thinking-budget", "4096")
        self.connect("stop")
        (self.state / "connect" / "thinking").write_text("")

        result = self.connect()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("is empty", result.stderr)
        self.assertEqual([], tool_processes(str(self.source)))

    def test_a_corrupt_kept_profile_is_refused_and_names_no_default(self):
        self.connect("--thinking", "bounded", "--thinking-budget", "4096")
        self.connect("stop")
        (self.state / "connect" / "thinking").write_text("bounded 4096 --maximal\n")

        result = self.connect()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a whole thinking profile", result.stderr)
        self.assertNotIn("thinking   : unrestricted", result.stdout)
        self.assertEqual([], tool_processes(str(self.source)))

    def test_a_restart_refuses_a_corrupt_kept_profile_and_stops_nothing(self):
        # The refusal must come before the restart's stop: a running bridge
        # is left running, not stopped into a start that would be refused.

        self.connect("--thinking", "bounded", "--thinking-budget", "4096")
        running = self.pid("bridge")
        (self.state / "connect" / "thinking").write_text("yolo\n")

        result = self.connect("restart")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a whole thinking profile", result.stderr)
        self.assertEqual(running, self.pid("bridge"))

    def test_an_explicit_profile_still_replaces_a_corrupt_kept_one(self):
        self.connect("--thinking", "bounded", "--thinking-budget", "4096")
        self.connect("stop")
        (self.state / "connect" / "thinking").write_text("yolo\n")

        result = self.connect("--thinking", "bounded", "--thinking-budget", "8192")

        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("--thinking=bounded --thinking-budget=8192",
                      " ".join(tool_processes(str(self.source))))
        self.assertEqual("bounded 8192\n",
                         (self.state / "connect" / "thinking").read_text())

    def test_the_status_shows_a_corrupt_kept_profile_as_corrupt(self):
        self.connect("--thinking", "bounded", "--thinking-budget", "4096")
        self.connect("stop")
        (self.state / "connect" / "thinking").write_text("yolo\n")

        result = self.connect("status")

        self.assertRegex(result.stdout, r"thinking\s+not a thinking profile")
        self.assertNotRegex(result.stdout, r"thinking\s+unrestricted")

    def test_a_start_asking_another_profile_does_not_change_the_running_one(self):
        self.connect()
        result = self.connect("--thinking", "bounded", "--thinking-budget", "4096")

        self.assertIn("restart --thinking bounded --thinking-budget 4096", result.stdout)
        self.assertRegex(result.stdout, r"thinking\s+unrestricted")

    # ── the served context of the model server, shown for visibility ──

    def serve(self, props, models):
        """A local model server: serves the two documents status asks for.

        A route left out of the mapping answers 404, the way an endpoint the
        server does not carry does. Returns the API base (…/v1) to point
        SPEAR_API_BASE at.
        """

        class Handler(http.server.BaseHTTPRequestHandler):
            routes = {}

            def do_GET(self):
                body = Handler.routes.get(self.path)
                if body is None:
                    self.send_response(404)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(json.dumps(body).encode("utf-8"))

            def log_message(self, *args):
                pass

        Handler.routes = {"/props": props, "/v1/models": models}
        server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(lambda: (server.shutdown(), server.server_close(),
                                 thread.join(timeout=5)))
        return f"http://127.0.0.1:{server.server_port}/v1"

    def test_status_shows_the_served_window_and_labels_the_training_limit(self):
        api = self.serve({"default_generation_settings": {"n_ctx": 262144}},
                         {"data": [{"id": "qwen4", "meta": {"n_ctx_train": 1048576}}]})
        result = self.connect("status", env={**self.env, "SPEAR_API_BASE": api})

        self.assertRegex(result.stdout, r"inference context\s+262144 tokens served")
        self.assertRegex(result.stdout,
                         r"model training limit 1048576 tokens .*not allocated")

        # The trained length is a ceiling the weights carry, never the
        # window the server serves: it must not be reported as served.

        self.assertNotIn("1048576 tokens served", result.stdout)

    def test_a_training_limit_alone_is_never_reported_as_served_context(self):
        api = self.serve({"default_generation_settings": {"model": "qwen4"}},
                         {"data": [{"id": "qwen4", "meta": {"n_ctx_train": 1048576}}]})
        result = self.connect("status", env={**self.env, "SPEAR_API_BASE": api})

        self.assertRegex(result.stdout, r"inference context unavailable")
        self.assertRegex(result.stdout, r"training limit 1048576 is not allocated")
        self.assertNotIn("1048576 tokens served", result.stdout)

    def test_an_unreachable_model_server_never_makes_status_fail(self):
        # With both up, status is ready and returns 0; an unreachable model
        # server may only add its line, never turn that code into a failure.

        self.connect()
        baseline = self.connect("status")
        self.assertEqual(baseline.returncode, 0, baseline.stderr + baseline.stdout)

        dead = f"http://127.0.0.1:{free_port()}/v1"
        result = self.connect("status", env={**self.env, "SPEAR_API_BASE": dead})

        self.assertEqual(result.returncode, baseline.returncode)
        self.assertRegex(result.stdout,
                         r"inference context unavailable.*not answering")

    def test_a_pid_that_is_not_ours_is_never_signalled(self):
        stranger = subprocess.Popen(["sleep", "300"])
        self.run_dir.mkdir(mode=0o700)

        try:
            for name in ("bridge", "tunnel"):
                (self.run_dir / f"{name}.pid").write_text(str(stranger.pid))

            self.connect("stop")
            self.assertIsNone(stranger.poll())
        finally:
            stranger.kill()
            stranger.wait()

    def test_no_secret_reaches_a_log_the_profile_or_the_console(self):
        result = self.connect()
        conf = self.state / "connect"
        written = [conf / "tunnel-client.yaml", *(conf / "logs").iterdir(),
                   self.argv_log]

        for secret in (TOKEN, KEY):
            self.assertNotIn(secret, result.stdout + result.stderr)

            for path in written:
                self.assertNotIn(secret, path.read_text(), path)

        profile = (conf / "tunnel-client.yaml").read_text()
        self.assertIn('api_key: "env:CONTROL_PLANE_API_KEY"', profile)
        self.assertIn(f'Authorization: "file:{conf}/bridge.auth"', profile)
        self.assertEqual(stat.S_IMODE((conf / "bridge.auth").stat().st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(conf.stat().st_mode), 0o700)

    def test_the_bridge_listens_on_the_loopback_with_its_token(self):
        self.connect()
        bridge = " ".join(tool_processes("chatgpt_bridge.py"))

        self.assertIn("--host 127.0.0.1", bridge)
        self.assertIn(f"--root {self.source}", bridge)

    def test_without_a_terminal_a_missing_credential_is_an_error_not_a_prompt(self):
        env = {**self.env}
        del env["CONTROL_PLANE_API_KEY"], env["SPEAR_TUNNEL_ID"]
        (self.state / "connect" / "tunnel.conf").unlink()
        result = self.connect(env=env)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("spear-connect setup", result.stderr)

    def test_the_token_of_a_bridge_started_by_hand_is_kept(self):
        former = self.state / "home" / ".local" / "state" / "spear" / "bridge"
        former.mkdir(parents=True)
        (former / "token").write_text("former-token\n")
        env = {**self.env}
        del env["SPEAR_BRIDGE_TOKEN"]
        self.connect(env=env)

        self.assertEqual((self.state / "bridge" / "token").read_text(), "former-token\n")
        self.assertEqual(stat.S_IMODE((self.state / "bridge" / "token").stat().st_mode), 0o600)

    def test_a_checkout_that_is_not_one_is_refused(self):
        shutil.rmtree(self.source / ".git")
        result = self.connect()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not a git checkout", result.stderr)


class SpearChatSource(unittest.TestCase):

    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="spear-chat-source-"))
        self.source = self.temp / "spear"
        self.image = self.temp / "image"
        (self.source / "client" / "cli" / "__pycache__").mkdir(parents=True)
        (self.source / "client" / "cli" / "rag_chat.py").write_text("print('v1')\n")
        (self.source / "client" / "cli" / "__pycache__" / "x.pyc").write_text("")
        (self.source / "client" / "projects.json").write_text("{\"checkout\": 1}")
        (self.image / "chromadb").mkdir(parents=True)
        (self.image / "projects.json").write_text("{\"image\": 1}")
        (self.image / "cli").mkdir()

    def tearDown(self):
        shutil.rmtree(self.temp, ignore_errors=True)

    def snapshot(self):
        env = {**os.environ, "SPEAR_SOURCE": str(self.source),
               "SPEAR_IMAGE_APP": str(self.image),
               "SPEAR_SNAPSHOTS": str(self.temp / "snapshots")}
        result = subprocess.run(["bash", str(CHAT_SOURCE), "--snapshot"], env=env,
                                capture_output=True, text=True, check=True)
        return Path(result.stdout.strip())

    def test_the_code_is_the_checkouts_and_the_content_the_images(self):
        app = self.snapshot()

        self.assertEqual((app / "cli" / "rag_chat.py").read_text(), "print('v1')\n")
        self.assertFalse((app / "cli").is_symlink())
        self.assertFalse((app / "cli" / "__pycache__").exists())
        self.assertEqual(os.readlink(app / "chromadb"), str(self.image / "chromadb"))
        self.assertEqual((app / "projects.json").read_text(), "{\"image\": 1}")

    def test_the_same_code_is_one_snapshot_and_a_change_is_another(self):
        first = self.snapshot()
        self.assertEqual(self.snapshot(), first)

        (self.source / "client" / "cli" / "rag_chat.py").write_text("print('v2')\n")
        second = self.snapshot()

        self.assertNotEqual(second, first)
        self.assertEqual((first / "cli" / "rag_chat.py").read_text(), "print('v1')\n")


class TheImageCarriesThePinnedTunnelClient(unittest.TestCase):

    def setUp(self):
        self.harness = (DOCKER / "Dockerfile.harness").read_text()

    def test_the_version_and_both_digests_are_pinned(self):
        self.assertRegex(self.harness, r"ARG TUNNEL_CLIENT_VERSION=\d+\.\d+\.\d+\n")

        for arch in ("AMD64", "ARM64"):
            self.assertRegex(self.harness,
                             rf"ARG TUNNEL_CLIENT_SHA256_{arch}=[0-9a-f]{{64}}\n")

    def test_the_download_is_checked_before_it_is_used(self):
        fetch = self.harness[self.harness.index("AS tunnel-fetch"):
                             self.harness.index("AS tools")]

        self.assertLess(fetch.index("sha256sum -c"), fetch.index("unzip -q"))
        self.assertIn("tunnel-client --version", fetch)

    def test_the_harness_and_the_code_layer_both_take_the_tools(self):
        self.assertRegex(self.harness, r"FROM runtime AS harness\nCOPY --from=tools / /")
        self.assertIn("COPY --from=tools / /", (DOCKER / "Dockerfile.code").read_text())
        self.assertIn("tools=docker-image://",
                      (REPO / "scripts" / "docker" / "build-tiered.sh").read_text())

    def test_the_commands_are_installed_and_executable(self):
        copied = re.search(r"(docker/spear-shell(?:[^\n]|\\\n)*?) /usr/local/bin/\n", self.harness)

        for name in ("spear-connect", "spear-chat-source"):
            self.assertIn(f"docker/{name}", copied.group(1))
            self.assertTrue(os.access(DOCKER / name, os.X_OK), name)

    def test_the_entrypoint_runs_the_code_spear_app_names_on_the_images_interpreter(self):
        entrypoint = (DOCKER / "entrypoint.sh").read_text()

        self.assertIn('APP="${SPEAR_APP:-/opt/spear/client}"', entrypoint)
        self.assertIn('exec "$PY" "$APP/cli/rag_chat.py" "$@"', entrypoint)

    def test_no_credential_is_a_build_argument(self):
        for dockerfile in DOCKER.glob("Dockerfile*"):
            args = re.findall(r"^ARG (\w+)", dockerfile.read_text(), re.M)

            for arg in args:
                self.assertNotRegex(arg, r"KEY|TOKEN|SECRET|PASSWORD", dockerfile.name)


FAKE_DOCKER = r'''#!/bin/sh
case "$1 $2" in
    "image inspect")
        case "$*" in *Labels*) echo sha256:0123456789abcdef ;; esac
        exit 0 ;;
    "volume ls"|"volume inspect") exit 0 ;;
esac
case "$*" in
    *"--entrypoint /opt/spear/client/bin/python"*) exit 0 ;;
esac
printf '%s\n' "$@" > "$DOCKER_ARGS"
'''


class TheLauncherBindsTheCheckout(unittest.TestCase):

    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="spear-launcher-"))
        bin_dir = self.temp / "bin"
        bin_dir.mkdir()
        (bin_dir / "docker").write_text(FAKE_DOCKER)
        (bin_dir / "docker").chmod(0o755)
        home = self.temp / "home"
        (home / ".config" / "spear").mkdir(parents=True)
        (home / ".config" / "spear" / "local.conf").write_text(
            "SPEAR_IMAGE=spear:test\nSPEAR_PROVIDER=anthropic\nANTHROPIC_API_KEY=x\n")
        self.args = self.temp / "docker-args"
        self.env = {**os.environ, "HOME": str(home), "DOCKER_ARGS": str(self.args),
                    "PATH": f"{bin_dir}:{os.environ['PATH']}"}
        self.env.pop("SPEAR_SOURCE", None)
        self.elsewhere = self.temp / "work"
        self.elsewhere.mkdir()

    def tearDown(self):
        shutil.rmtree(self.temp, ignore_errors=True)

    def launch(self, cwd, extra_env=None):
        subprocess.run(["bash", str(LAUNCHER)], cwd=cwd, env={**self.env, **(extra_env or {})},
                       capture_output=True, text=True, check=True, stdin=subprocess.DEVNULL)
        args = self.args.read_text().splitlines()
        binds = [args[i + 1] for i, arg in enumerate(args) if arg == "-v"]
        return args, binds

    def test_its_own_checkout_is_bound_writable_at_the_fixed_path(self):
        args, binds = self.launch(self.elsewhere)

        self.assertIn(f"{REPO}:/opt/llm/spear", binds)
        self.assertIn(f"{self.elsewhere}:{self.elsewhere}", binds)
        self.assertIn("SPEAR_SOURCE=/opt/llm/spear", args)

    def test_inside_the_checkout_there_is_one_bind_and_the_directory_follows(self):
        args, binds = self.launch(REPO / "docker")

        self.assertEqual([b for b in binds if b.startswith(str(REPO))],
                         [f"{REPO}:/opt/llm/spear"])
        self.assertEqual(args[args.index("-w") + 1], "/opt/llm/spear/docker")

    def test_none_binds_nothing(self):
        args, binds = self.launch(self.elsewhere, {"SPEAR_SOURCE": "none"})

        self.assertFalse([b for b in binds if b.endswith(":/opt/llm/spear")])
        self.assertNotIn("SPEAR_SOURCE=/opt/llm/spear", args)


if __name__ == "__main__":
    unittest.main()