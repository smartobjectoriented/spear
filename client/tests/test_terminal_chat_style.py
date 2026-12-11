"""Exercise the real Readline input and output through a Linux pseudo-terminal."""
import errno
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import sys
import termios
import time
import unittest

CLIENT = Path(__file__).resolve().parents[1]
LEGACY = "\x01\x1b[1m\x02> \x01\x1b[0m\x02"
BG = b"\x1b[48;2;37;59;80m"
BODY = b"\x1b[1;38;2;255;255;255m"
READY = BG + BODY + b"\x1b[K  "
RESET = b"\x1b[0m\x1b[K"
SPEAR = "\x1b[1;38;2;117;214;176m◆ SPEAR\x1b[0m".encode()

CHILD = r"""
import json
import readline
from cli import terminal_ui as ui

readline.parse_and_bind("set enable-bracketed-paste on")
readline.parse_and_bind("set editing-mode emacs")
legacy = "\x01\x1b[1m\x02> \x01\x1b[0m\x02"
while True:
    try:
        value = ui.read_user_input(legacy)
    except KeyboardInterrupt:
        print("INTERRUPTED", flush=True)
        continue
    except EOFError:
        print("EOF", flush=True)
        break
    ui.print_spear_heading()
    ui.tool_use("read_file", "trajectory.c")
    ui.print_assistant("Response.")
    print("VALUE=" + json.dumps(value, ensure_ascii=False), flush=True)
"""


def child_env(**overrides):
    env = os.environ.copy()
    for key in ("SPEAR_BRIDGE_SESSION", "NO_COLOR"):
        env.pop(key, None)
    env.update(PYTHONPATH=str(CLIENT), TERM="xterm-256color",
               COLORTERM="truecolor", INPUTRC="/dev/null", PYTHONIOENCODING="utf-8")
    env.update(overrides)
    return env


class TerminalChatStyleTests(unittest.TestCase):
    def start_terminal(self, **env):
        pid, fd = pty.fork()
        if pid == 0:
            os.execve(sys.executable, [sys.executable, "-c", CHILD], child_env(**env))
        self.addCleanup(self.stop_terminal, pid, fd)
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 48, 0, 0))
        return fd

    @staticmethod
    def stop_terminal(pid, fd):
        try:
            os.kill(pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        os.close(fd)
        os.waitpid(pid, 0)

    def read_until(self, fd, marker, after=b""):
        output = b""
        deadline = time.monotonic() + 8

        def ready():
            start = output.find(after)
            return start >= 0 and marker in output[start + len(after):]

        while not ready() and time.monotonic() < deadline:
            if select.select([fd], [], [], 0.1)[0]:
                try:
                    chunk = os.read(fd, 65536)
                except OSError as exc:
                    if exc.errno == errno.EIO:
                        break
                    raise
                if not chunk:
                    break
                output += chunk
        self.assertTrue(ready(), repr(output))
        return output

    def test_readline_editing_history_and_multiline_paste(self):
        fd = self.start_terminal()
        start = self.read_until(fd, READY)
        self.assertIn("❯ YOU".encode(), start)
        os.write(fd, b"trajectory\x01Analyze \x05 now\r")
        first = self.read_until(fd, READY, after=b'VALUE="Analyze trajectory now"')
        self.assertIn(b'VALUE="Analyze trajectory now"', first)
        self.assertIn(RESET, first)
        self.assertIn(SPEAR, first)
        self.assertIn("⎿ read_file: trajectory.c".encode(), first)
        self.assertIn(b"Response.", first)
        self.assertLess(first.index(RESET), first.index(SPEAR))

        os.write(fd, b"\x1b[A\r")
        recalled = self.read_until(fd, READY, after=b'VALUE="Analyze trajectory now"')
        self.assertIn(b'VALUE="Analyze trajectory now"', recalled)

        text = "Analyse la trajectoire " + "long " * 20 + "\nsecond line\nthird line"
        os.write(fd, b"\x1b[200~" + text.encode() + b"\x1b[201~\r")
        pasted = self.read_until(fd, READY, after=b"VALUE=")
        expected = ("VALUE=" + json.dumps(text, ensure_ascii=False)).encode()
        self.assertIn(expected, pasted)
        self.assertIn(b"(3 lines pasted)", pasted)
        self.assertLess(pasted.index(RESET), pasted.index(SPEAR))

    def test_unbracketed_multiline_paste(self):
        fd = self.start_terminal()
        self.read_until(fd, READY)
        os.write(fd, b"first\nsecond\nthird\n")
        output = self.read_until(fd, READY)
        self.assertIn(b'VALUE="first\\nsecond\\nthird"', output)
        self.assertIn(b"(3 lines pasted)", output)
        self.assertLess(output.index(RESET), output.index(SPEAR))

    def test_interrupt_and_eof_restore_terminal(self):
        fd = self.start_terminal()
        self.read_until(fd, READY)
        os.write(fd, b"cancel me\x03")
        interrupted = self.read_until(fd, READY, after=b"INTERRUPTED")
        self.assertIn(RESET + b"INTERRUPTED", interrupted)
        os.write(fd, b"\x04")
        ended = self.read_until(fd, b"EOF")
        self.assertIn(RESET + b"EOF", ended)

    def test_no_color_headings(self):
        fd = self.start_terminal(NO_COLOR="1")
        start = self.read_until(fd, b"> YOU\r\n\x1b[?2004h  ")
        self.assertNotIn(BG, start)
        os.write(fd, b"hello\r")
        output = self.read_until(fd, b"> YOU\r\n\x1b[?2004h  ")
        self.assertIn(b"* SPEAR", output)
        self.assertNotIn(BG, output)
        self.assertIn(b'VALUE="hello"', output)

    def test_pipe_preserves_bridge_marker_and_multiline_protocol(self):
        result = subprocess.run([sys.executable, "-c", CHILD],
            input="one\n\x1b[200~first\nsecond\x1b[201~\n",
            env=child_env(SPEAR_BRIDGE_SESSION="test"), text=True,
            capture_output=True, timeout=10, check=True)
        self.assertEqual(result.stdout.count(LEGACY), 3)
        self.assertNotIn("YOU", result.stdout)
        self.assertNotIn("◆ SPEAR", result.stdout)
        self.assertIn('VALUE="one"', result.stdout)
        self.assertIn('VALUE="first\\nsecond"', result.stdout)


if __name__ == "__main__":
    unittest.main()
