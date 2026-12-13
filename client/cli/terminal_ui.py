"""The operator's terminal: status line, spinners, interrupts and printing."""

import os
import fcntl
import select
import re
import sys
import math
import signal
import time
import difflib
import threading
from contextlib import contextmanager


@contextmanager
def interruptible(source):
    """Make Ctrl+C cancel the running turn instead of doing nothing.

    The runtime already polls a cancellation token at six points -- between
    rounds, before a tool call, after one -- and ends the turn cleanly when
    it is set. Nothing ever set it: AgentContext defaults to NEVER_CANCELLED
    and the CLI never passed anything else, so the cooperative path existed
    and was never armed. Measured, not assumed: SIGINT to the interpreter
    mid-turn left the turn running and the prompt gone, thirty seconds on.

    The FIRST interrupt asks the turn to stop, which lets the harness write
    its session, keep what the turn already did, and answer. A SECOND one
    restores Python's own handler, so a turn wedged somewhere that never
    polls can still be killed the ordinary way rather than trapping the
    operator in their own shell.
    """
    def on_interrupt(signum, frame):
        if source.cancel("interrupted by the operator"):
            print(f"\n{C_DIM}⏺ stopping this turn — ctrl+c again to force"
                  f"{C_RST}", flush=True)

            return

        signal.signal(signal.SIGINT, previous)
        raise KeyboardInterrupt

    stop = threading.Event()

    def watchdog():
        """Cancel a turn that has gone quiet, since it cannot cancel itself.

        One poll is one `LIVENESS.watchdog`: the decision and the
        cooperative cancellation request are a single act against one
        snapshot of the liveness state, so a step closing between the two
        cannot leave the turn cancelled by an allowance that no longer
        exists. The console and trace notices are said afterwards, outside
        any lock."""
        while not stop.wait(5):
            if watchdog_notice(LIVENESS.watchdog(source, TURN_LIVENESS_SECONDS)):
                return

    LIVENESS.touch()
    watcher = threading.Thread(target=watchdog, daemon=True)
    watcher.start()

    try:
        previous = signal.signal(signal.SIGINT, on_interrupt)
    except ValueError:
        # Not the main thread; leave the default handler alone.
        try:
            yield
        finally:
            stop.set()

        return

    try:
        yield
    finally:
        stop.set()
        signal.signal(signal.SIGINT, previous)

def watchdog_notice(decision):
    """Say the watchdog's decision -- console, then the append-only trace
    for a step overrun -- and report whether the turn was cancelled.

    Said OUTSIDE the lock the decision was taken under: the notice must
    never be the reason another thread waits on the liveness state, and a
    failed print must not swallow the cancellation that already landed.
    The silent-provider message is the historical one, kept distinct from
    a step overrun, which names the step and how long it ran."""
    if decision is None:
        return False

    if decision[0] == "overrun":
        _, name, elapsed, task_id = decision

        try:
            print(f"\n{C_DIM}⏺ the harness's {name} has run for "
                  f"{int(elapsed)}s — stopping this turn{C_RST}",
                  flush=True)
        except Exception:
            pass

        trace_harness_overrun(name, elapsed, task_id or "unknown")

        return True

    # The threshold the decision was taken under, carried in the decision
    # itself: the configured global may be a different setting by the time
    # the notice is said, and a message that quotes it would name a
    # threshold that never cancelled anything.
    _, threshold = decision

    try:
        print(f"\n{C_DIM}⏺ nothing has happened for "
              f"{threshold}s — stopping this turn{C_RST}",
              flush=True)
    except Exception:
        pass

    return True


C_TOOL = "\033[36m"
C_WARN = "\033[33m"
C_OK = "\033[32m"
C_ERR = "\033[31m"
C_RST = "\033[0m"
C_DIM = "\033[2m"
C_BOLD = "\033[1m"
C_ACCENT = "\033[38;5;77m"    # the platform green
C_CODE = "\033[38;5;114m"     # soft green for inline code


# The interactive conversation is visually separate from the pipe protocol.
# Never change the prompt marker consumed by the ChatGPT bridge.
def interactive_chat():
    return ("SPEAR_BRIDGE_SESSION" not in os.environ
            and sys.stdin.isatty() and sys.stdout.isatty())


def _chat_colors():
    """Return background, user label, user text and assistant label styles."""
    term = os.environ.get("TERM", "")
    if "NO_COLOR" in os.environ or term in ("", "dumb"):
        return None
    if (os.environ.get("COLORTERM", "").lower() in ("truecolor", "24bit")
            or "direct" in term or "truecolor" in term):
        return ("\033[48;2;37;59;80m", "\033[1;38;2;141;215;255m",
                "\033[1;38;2;255;255;255m", "\033[1;38;2;117;214;176m")
    if "256color" in term:
        return ("\033[48;5;24m", "\033[1;38;5;117m",
                "\033[1;38;5;255m", "\033[1;38;5;79m")
    return ("\033[44m", "\033[1;96m", "\033[1;97m", "\033[1;92m")


@contextmanager
def operator_prompt(legacy_prompt):
    """Style the actual Readline input, rather than echoing the prompt twice.

    Readline must not count ANSI sequences as visible characters. Leave
    the body style active through multiline paste capture, and always
    restore the terminal before any tool, response or interruption notice.
    """
    if not interactive_chat():
        yield legacy_prompt
        return

    colors = _chat_colors()
    if colors is None:
        print("\n> YOU", flush=True)
        yield "  "
        return

    bg, label, body, _ = colors
    print(f"\n{bg}{label}  ❯ YOU\033[K{C_RST}", flush=True)
    try:
        yield f"\001{bg}{body}\033[K\002  "
    finally:
        # The accepted line already ended with a newline. Clear the new
        # line's background as well, without erasing the submitted text.
        sys.stdout.write(C_RST + "\033[K")
        sys.stdout.flush()


def print_spear_heading():
    """One assistant heading per accepted interactive entry."""
    if not interactive_chat():
        return
    colors = _chat_colors()
    if colors is None:
        print("\n* SPEAR", flush=True)
    else:
        print(f"\n{colors[3]}◆ SPEAR{C_RST}", flush=True)


# The operator's typed line arrives through the terminal's line discipline,
# which in canonical mode delivers at most N_TTY_BUF_SIZE/2 bytes (4095 on
# Linux) per line and silently discards the rest. Readline assembles the
# line itself, so canonical mode's buffer is a cap nothing here needs.
# Clearing ICANON on the pty removes the cap; bracketed paste, editing and
# history all live above the line discipline and are untouched. The flag is
# cleared only around the read and restored immediately after it returns or
# raises, so SPEAR's work and any subprocess it launches never inherit a
# noncanonical tty.

def _uncapped_input_line(prompt):
    """Capture one input line with the canonical line-length cap removed.

    GNU readline assembles the line itself and reads with VMIN/VTIME, so
    it does not need the line discipline's line buffer -- which in Linux
    canonical mode delivers at most 4095 bytes and discards the rest of
    a longer line silently. setcbreak clears ICANON and leaves VMIN/VTIME
    at readline's values, which is exactly the mode readline prefers.
    Ctrl+D no longer ends an empty line at the kernel; readline reports
    end-of-file on it itself, as it already did for non-empty lines.

    The cap is lifted only for the duration of this one capture -- the
    whole bracketed/unbracketed paste slurp included -- and the exact
    original attrs are restored in a finally as soon as input returns or
    raises, including on Ctrl-C and EOF. If setting cbreak fails the
    captured attrs are restored anyway and the plain read runs as before,
    with the canonical cap intact.
    """
    import termios
    import tty

    fd = sys.stdin.fileno()

    if not sys.stdin.isatty():
        return _capture_user_input(prompt)

    attrs = None
    try:
        attrs = termios.tcgetattr(fd)
        tty.setcbreak(fd)
    except (ValueError, OSError):
        # Not a pty we may control, or cbreak refused: if attrs were
        # captured, restore them; the canonical cap then stays, as it
        # always did.
        if attrs is not None:
            try:
                termios.tcsetattr(fd, termios.TCSANOW, attrs)
            except (ValueError, OSError):
                pass

    try:
        return _capture_user_input(prompt)
    finally:
        if attrs is not None:
            try:
                termios.tcsetattr(fd, termios.TCSANOW, attrs)
            except (ValueError, OSError):
                pass


def read_user_input(legacy_prompt):
    """Keep input capture and display separate from the submitted text."""
    with operator_prompt(legacy_prompt) as prompt:
        text = _uncapped_input_line(prompt)
    n = text.count("\n") + 1
    if n > 1:
        notice = f"  ({n} lines pasted)"
        if interactive_chat() and _chat_colors() is None:
            print(notice)
        else:
            print(f"{C_DIM}{notice}{C_RST}")
    return text


def _capture_user_input(prompt):
    """input() + RELIABLE multi-line paste capture. A big paste arrives as
    many lines; the old flat 80 ms slurp dropped most of it (you'd see
    "2 lines pasted" for a 50-line paste). Two robust paths:
      A) bracketed-paste markers (ESC[200~ … ESC[201~) → read until the end
         marker, independent of timing (bullet-proof when present);
      B) no markers → a TWO-PHASE timing slurp: 0.05 s after a normal typed
         line (returns fast), but once more lines are pending (a paste) we
         widen the gap to 0.4 s and keep reading until it drains."""
    first = input(prompt)
    PSTART, PEND = "\x1b[200~", "\x1b[201~"

    # A pipe has no paste timing to go by, so a line is a message, unless
    # the writer brackets a multi-line one with the paste markers: that is
    # how a driving process (bridge/chatgpt_bridge.py) sends one whole.

    if not sys.stdin.isatty() and PSTART not in first:
        return first.strip()

    if PSTART in first:                          # ── A) bracketed paste
        buf = first.split(PSTART, 1)[1]
        parts = []

        while PEND not in buf:
            parts.append(buf)
            nxt = sys.stdin.readline()

            if not nxt:
                break

            buf = nxt.rstrip("\n")

        parts.append(buf.split(PEND, 1)[0])
        text = "\n".join(parts).strip()
    else:                                        # ── B) two-phase timing
        # Read the rest with os.read on the raw fd, never with
        # sys.stdin.readline(). The buffered reader pulls EVERYTHING
        # pending into Python's own buffer and returns one line; select
        # then looks at the kernel fd, finds it empty, and the loop exits
        # while the remaining lines sit unreachable in that buffer. A
        # three-line paste arrived as two.

        fl = fcntl.fcntl(0, fcntl.F_GETFL)
        fcntl.fcntl(0, fcntl.F_SETFL, fl | os.O_NONBLOCK)

        try:
            rest, gap = "", 0.05

            while select.select([sys.stdin], [], [], gap)[0]:
                try:
                    block = os.read(0, 65536)
                except BlockingIOError:
                    break

                if not block:
                    break

                rest += block.decode("utf-8", "replace")
                gap = 0.4                        # paste detected → tolerate gaps
        finally:
            fcntl.fcntl(0, fcntl.F_SETFL, fl)

        lines = [first] + rest.splitlines()
        text = "\n".join(lines).strip()

    return text


# ── Claude Code-style UI ─────────────────────────────────────────────

ANSI_RE = re.compile(r"\033\[[0-9;]*m")


def vlen(s):
    """Visible length (ANSI codes stripped)."""
    return len(ANSI_RE.sub("", s))


# The spinner runs in its own thread and repaints with "\r\033[K" -- carriage
# return, then erase to end of line. Anything another thread is midway through
# printing on that line is erased with it, and the line simply never appears.
# That is how an `edit_file` that HAD applied showed a diff and then no result
# at all: the model, told nothing, abandoned the tool that had just worked and
# went off rewriting the file with shell splices. Every terminal write that
# must survive takes this lock; the spinner holds it while it repaints.

TERMINAL_LOCK = threading.RLock()


class StatusLine:
    """The one line the harness uses to say what it is doing right now.

    Two rules, and both come from watching it get them wrong.

    IT IS NEVER BLANKED. The old spinner erased its line when an activity
    ended, so a one-second call followed by three seconds of silence showed
    the label, wiped it, and left the operator staring at nothing during the
    part they most wanted explained. The text stays until something replaces
    it.

    IT IS NEVER STACKED. The first attempt at a fix left each finished
    activity behind on its own line, and a turn then trailed a column of
    "Thinking… 4s" above the work. There is one status line. A new activity
    overwrites it; real output erases it and takes the line for itself.

    Erasing on real output is why this exists as an object rather than a
    convention: every print in the client would otherwise have to remember,
    and one that forgot would append to a spinner mid-frame.
    """

    def __init__(self):
        self.pending = False
        self.writing = False

        # One clock for the whole turn. Each round used to start a fresh
        # spinner, and since the label does not change between rounds
        # ("Analyzing results…" over and over) the only visible signal was a
        # counter jumping back to zero -- which reads as a restart when the
        # turn is simply still going. It runs from the prompt to the answer.
        self.turn_t0 = None

    def begin_turn(self):
        self.turn_t0 = time.time()

    def end_turn(self):
        self.turn_t0 = None

    def elapsed(self, fallback):
        """Seconds to show: the turn's, when a turn is running."""
        return time.time() - (self.turn_t0 if self.turn_t0 is not None
                              else fallback)

    def show(self, text):
        with TERMINAL_LOCK:
            self.writing = True

            try:
                sys.stdout.write("\r\033[K" + text)
                sys.stdout.flush()
                self.pending = True
            finally:
                self.writing = False

    def clear(self):
        """Take the line back, for something that needs to keep it."""
        with TERMINAL_LOCK:
            if not self.pending:
                return

            self.writing = True

            try:
                sys.stdout.write("\r\033[K")
                sys.stdout.flush()
                self.pending = False
            finally:
                self.writing = False


STATUS = StatusLine()


class _StatusAwareStdout:
    """Anything printed takes the status line back before it prints.

    A single point of control, so no caller has to remember. The status
    line's own writes are exempt, or clearing would recurse forever.
    """

    def __init__(self, stream):
        self._stream = stream

    def write(self, text):
        if text and not STATUS.writing and STATUS.pending:
            STATUS.clear()

        return self._stream.write(text)

    def flush(self):
        return self._stream.flush()

    def __getattr__(self, name):
        return getattr(self._stream, name)


sys.stdout = _StatusAwareStdout(sys.stdout)


@contextmanager
def terminal_output():
    with TERMINAL_LOCK:
        yield


class Spinner:
    """Animated spinner during LLM calls, Claude Code style:
    ✻ Thinking… (3s · ctrl+c to interrupt)"""
    FRAMES = "·✢✳✶✻✶✳✢"

    def __init__(self, label="Thinking…"):
        self.label = label
        self._stop = threading.Event()
        self._t = None
        self._t0 = 0.0
        self.tokens = 0   # live counter updated by the streaming consumer

    def __enter__(self):
        self._t0 = time.time()
        self._t = threading.Thread(target=self._run, daemon=True)
        self._t.start()

        return self

    @staticmethod
    def _fmt_tokens(n):
        # Claude-style: 999 -> "999", 1200 -> "1.2k", 12345 -> "12k"

        if n < 1000:
            return str(n)

        if n < 10000:
            return f"{n / 1000:.1f}".rstrip("0").rstrip(".") + "k"

        return f"{round(n / 1000)}k"

    @staticmethod
    def _fmt_elapsed(seconds):
        """Seconds while that stays readable, then minutes and seconds."""
        seconds = int(seconds)

        return (f"{seconds}s" if seconds < 60
                else f"{seconds // 60}m{seconds % 60:02d}s")

    def _run(self):
        i = 0

        while not self._stop.is_set():
            frame = self.FRAMES[i % len(self.FRAMES)]
            el = self._fmt_elapsed(STATUS.elapsed(self._t0))
            tok = (f" · {self._fmt_tokens(self.tokens)} tokens"
                   if self.tokens else "")

            STATUS.show(
                f"{C_ACCENT}{frame}{C_RST} {self.label} "
                f"{C_DIM}({el}{tok} · ctrl+c to interrupt){C_RST}")

            time.sleep(0.12)
            i += 1

    def __exit__(self, *exc):
        self._stop.set()

        if self._t:
            self._t.join(timeout=1)

        elapsed = self._fmt_elapsed(STATUS.elapsed(self._t0))
        tokens = (f" · {self._fmt_tokens(self.tokens)} tokens"
                  if self.tokens else "")

        # Left standing, static: no glyph, no interrupt hint, no newline.
        # It is what the harness last did, and it holds the line until the
        # next activity overwrites it or real output takes it away.
        STATUS.show(f"{C_DIM}  {self.label} {elapsed}{tokens}{C_RST}")


class SpinnerProgress:
    """The phases of a long operator command, on the spinner.

    The phase being worked on is the spinner's label, with its percentage and
    an estimate where it walks a known count; a phase that ends is left behind
    as a line of its own with how long it took. A progress line printed beside
    the spinner would have fought it for the same terminal line.
    """

    def __init__(self, spinner):
        self.spinner = spinner
        self.label = None
        self.t0 = 0.0
        self.phase = 0

    def __call__(self, label, done=None, total=None):
        now = time.time()

        if label != self.label:
            self._close(now)
            self.label, self.t0 = label, now
            self.phase += 1

        text = f"[{self.phase}] {label}"
        elapsed = now - self.t0

        if done is not None and total:
            text += f" {done * 100 // total}% ({done}/{total})"

            if 0 < done < total and elapsed >= 1:
                text += (" ~" + Spinner._fmt_elapsed(elapsed * (total - done) / done)
                         + " left")

        self.spinner.label = text

    def finish(self):
        self._close(time.time())

    def _close(self, now):
        if self.label is not None:
            with terminal_output():
                print(f"  {C_DIM}⎿ [{self.phase}] {self.label} "
                      f"{Spinner._fmt_elapsed(now - self.t0)}{C_RST}")

        self.label = None


class Liveness:
    """When the turn last did something observable.

    The wall-clock budget is COOPERATIVE: check_wall_time runs when
    something is charged -- a tool call, a model call. A turn suspended in a
    read that never returns charges nothing, so it never consults the clock.
    One ran for eleven hours inside an eight-minute budget, overnight, and
    the only reason it stopped was that I killed it.
    So the clock needs a heartbeat that does not depend on the turn's
    cooperation: tokens arriving, a result printed, a notice. The spinner is
    deliberately NOT a heartbeat -- it animates whether or not the provider
    is answering, which is precisely the case being watched for.
    """

    def __init__(self):
        self.at = time.monotonic()
        self.until = 0.0

        # The harness step in flight, if any: a named piece of the harness's
        # own work (authorization, a write, a delete, the post-tool evidence)
        # that may take longer than the turn's silence threshold without
        # being a hung model. The whole step state is one tuple --
        # (name, deadline, task_id, started) -- published and restored as a
        # unit under `_step_lock`, so the watchdog never judges a
        # half-updated state or a step that has already closed. The
        # allowance is finite and belongs to the step itself: unlike a
        # command's `until`, which the sandbox may end, an overrun is this
        # watchdog's to cancel by name.
        self._step = None
        self._step_lock = threading.Lock()
        self.step_allowance = 120.0

    def touch(self):
        self.at = time.monotonic()

    @contextmanager
    def bounded(self, seconds):
        """A command that runs under its own timeout is alive until that
        timeout: a 600 s build is silent while it compiles, and the sandbox,
        not this watchdog, ends it if it overruns."""
        self.until = time.monotonic() + seconds

        try:
            yield
        finally:
            # The heartbeat and the clearing of `until` are one act under
            # the lock: clearing first would leave a window where the turn
            # has no bound and a stale clock, and a watchdog checking in
            # that window would read the command's own silence as the
            # turn's.
            with self._step_lock:
                self.until = 0.0
                self.at = time.monotonic()

    @contextmanager
    def harness_step(self, name, seconds=None, task_id=None):
        """A named step of the harness's own work that may take longer than
        the turn's silence threshold without being a hung model.

        Like `bounded`, the step is alive until its own allowance; unlike a
        command, which the sandbox ends when it overruns, an overrun is this
        watchdog's to end, and the step's name is what it must say. The
        step's whole state -- name, deadline, task id, start -- is one tuple,
        published and restored as a unit under the lock, so the watchdog
        never judges it half-updated and a closing step is simply gone.
        Steps nest -- an authorization inside a write -- and the outer
        step's own state comes back when the inner one closes."""
        allowance = self.step_allowance if seconds is None else seconds

        # The effective allowance is held to the rule, whichever door it
        # came in: a caller's explicit value AND the configured default
        # alike. None is the sentinel for "use the default", not an
        # invalid allowance in itself.
        if not _finite_positive(allowance):
            raise ValueError(f"harness step allowance must be finite and "
                             f"positive, got {allowance!r}")

        started = time.monotonic()
        step = (name, started + allowance, task_id, started)

        with self._step_lock:
            previous = self._step
            self._step = step

        try:
            yield
        finally:
            # The heartbeat is taken inside the same critical section that
            # restores the step state, so a watchdog never sees a turn
            # between "step gone" and "clock refreshed" -- a window it
            # would read as the harness going quiet.
            with self._step_lock:
                self.at = time.monotonic()
                self._step = previous

    def overrun(self, *, now=None):
        """(step, seconds, task_id) when a harness step is past its own
        deadline, else None."""
        with self._step_lock:
            step = self._step

        if step is None:
            return None

        name, deadline, task_id, started = step
        now = time.monotonic() if now is None else now

        return (name, now - started, task_id) if now > deadline else None

    def watchdog(self, source, threshold, *, now=None):
        """One watchdog decision, asked and taken in the same critical
        section: the snapshot is read under the lock and the cooperative
        cancellation is requested before it is released, so a step closing
        between the check and the request cannot leave the turn cancelled
        by an allowance that no longer exists. Returns a notice for the
        console and the trace -- `("overrun", name, elapsed, task_id)` or
        `("silent", threshold)` -- or None when the turn keeps going. A
        silent decision carries the threshold it was taken under, so the
        notice quotes the setting that actually cancelled the turn and
        not whatever the global reads when it is said."""
        now = time.monotonic() if now is None else now

        with self._step_lock:
            step = self._step

            if step is not None and now > step[1]:
                name, _, task_id, started = step
                elapsed = now - started

                if source.cancel(f"harness step {name} overrun: "
                                 f"{int(elapsed)}s"):
                    return ("overrun", name, elapsed, task_id)

                return None

            if step is None:
                silent = (0.0 if now < self.until
                          else now - max(self.at, self.until))
            else:
                silent = 0.0   # within its own deadline: the harness is working

            if silent < threshold:
                return None

            if source.cancel(f"no sign of life for {int(silent)}s"):
                return ("silent", threshold)

            return None

    def silent_for(self, *, now=None):
        now = time.monotonic() if now is None else now

        # A harness step within its own deadline is the harness working,
        # not the provider silent: it counts as life whatever the turn's
        # clock says. Past the deadline the watchdog's overrun branch owns
        # the turn, and the silence clock restarts from that deadline --
        # an overrun is cancelled at the step's allowance.
        with self._step_lock:
            step = self._step

        if step is not None:
            return 0.0 if now < step[1] else now - step[1]

        return 0.0 if now < self.until else now - max(self.at, self.until)


def _finite_positive(seconds):
    """A step allowance must be a finite, positive number: `float()` alone
    accepts inf and nan, and an infinite allowance would never overrun --
    the very hang the step exists to end."""
    try:
        value = float(seconds)
    except (TypeError, ValueError):
        return False

    return math.isfinite(value) and value > 0


LIVENESS = Liveness()

# How long a turn may show no sign of life before it is cancelled. Generous:
# a long build or a slow first token is not a hang, and the cancellation is
# cooperative anyway -- it asks the runtime to stop at its next poll point.
TURN_LIVENESS_SECONDS = int(os.environ.get("SPEAR_TURN_LIVENESS", "900"))

# How long one harness step may take before the watchdog ends the turn and
# says which step. A scope check measured 1,106 s of `authorize` that the
# turn threshold read as provider silence; the allowance is the harness's
# own budget for that work, kept apart from the model's. A setting that is
# not a finite positive number -- float() alone would accept inf or nan --
# falls back to the default rather than arming a step that never overruns.
_step_allowance = os.environ.get("SPEAR_HARNESS_STEP_ALLOWANCE", "300")
LIVENESS.step_allowance = (float(_step_allowance)
                           if _finite_positive(_step_allowance) else 300.0)


# The append-only trace notice for a step that overran its allowance, written
# on the same infrastructure the runtime's own stall detection uses. Imported
# here rather than at the top: terminal_ui is the CLI's lowest layer, and the
# trace stack (chat_settings) imports from this one.
def trace_harness_overrun(name, elapsed, task_id="unknown"):
    from cli.chat_settings import TRACE
    from state.tracing import EventType, EventStatus

    # Rounded, not truncated: the elapsed comes from a difference of
    # monotonic clocks, and a step checked exactly at its allowance can
    # come out a hair under it -- truncating then reported 4999 ms for a
    # 5 s allowance.
    TRACE.emit(EventType.STALLED_DETECTED, task_id,
               status=EventStatus.DETECTED, tool_name=name,
               duration_ms=round(elapsed * 1000),
               metadata={"harness_step": name,
                         "elapsed_seconds": int(elapsed)})


class CliRuntimeObserver:
    """Keep terminal rendering outside the provider-neutral runtime."""

    @contextmanager
    def model_activity(self, label):
        LIVENESS.touch()

        with Spinner(label) as spinner:
            def tick():
                spinner.tokens += 1
                LIVENESS.touch()

            yield tick

    def intermediate_text(self, text):
        LIVENESS.touch()
        print_assistant(text)
        print()

    def notice(self, kind, metadata):
        LIVENESS.touch()

        if kind == "verification_nudge":
            print(f"  {C_DIM}↪ nothing ran after the change — "
                  f"asking for verification{C_RST}")
        elif kind == "exploration_advisory":
            print(f"  {C_DIM}↪ strategy advisory: {metadata.get('actions')} actions "
                  f"without observed change or relevant successful verification{C_RST}")
        elif kind == "strategy_review":
            print(f"  {C_DIM}↪ H8 strategy review: {metadata.get('actions')} actions{C_RST}")
        elif kind == "strategy_experiment":
            print(f"  {C_DIM}↪ H8 {metadata.get('case')} {metadata.get('mode')}: "
                  f"advice={metadata.get('advice')}{C_RST}")
        elif kind == "trajectory_learning_recalled":
            print(f"  {C_DIM}↪ trajectory memory: relevant past observations{C_RST}")
        elif kind == "trajectory_learning_recorded":
            print(f"  {C_DIM}↪ trajectory memory: recorded {metadata.get('actions')} actions{C_RST}")
        elif kind == "trajectory_learning_error":
            print(f"  {C_DIM}↪ trajectory memory unavailable ({metadata.get('stage')}){C_RST}")
        elif kind == "causal_review":
            print(f"  {C_DIM}↪ causal review: {metadata.get('comparison')}; "
                  f"exit {metadata.get('exit_code')}; evaluating hypotheses{C_RST}")
        elif kind == "objective_review":
            print(f"  {C_DIM}↪ objective review: {metadata.get('total_actions')} actions; "
                  f"reassessing evidence and remaining uncertainty{C_RST}")
        elif kind == "task_scope_advisory":
            print(f"  {C_DIM}↪ task focus review: observed change outside initial "
                  f"focus; checking relevance, not restricting access{C_RST}")
        elif kind == "investigation_nudge":
            print(f"  {C_DIM}↪ enough investigation — asking the model "
                  f"to conclude{C_RST}")
        elif kind == "intent_judged":
            if metadata.get("write"):
                print(f"  {C_DIM}↪ read as a request to change the code "
                      f"(the verb list did not recognise it){C_RST}")
        elif kind == "identical_result":
            print(f"  {C_DIM}↪ {metadata.get('tool')} returned a result "
                  f"already seen this turn — saying so{C_RST}")
        elif kind == "retrieval_loop":
            print(f"  {C_DIM}↪ only searches so far — sending it to the "
                  f"files{C_RST}")
        elif kind == "stalled_without_redirect":
            spent = metadata.get("redirects_spent", {})
            print(f"  {C_DIM}↪ looping and nothing sent it back "
                  f"(wrote={metadata.get('wrote')}, "
                  f"write_request={metadata.get('write_request')}, "
                  f"redirects={spent}){C_RST}")
        elif kind == "reasoning_budget_reached":
            print(f"  {C_DIM}↪ reasoning budget reached ({metadata.get('budget')} tokens): "
                  f"the model was made to stop thinking and "
                  f"{'call a tool' if metadata.get('tool_calls') else 'answer'}{C_RST}")
        elif kind == "reasoning_budget_not_enforced":
            print(f"  {C_WARN}⚠ the server did not enforce the reasoning budget: "
                  f"{metadata.get('reasoning_tokens')} reasoning tokens for a budget of "
                  f"{metadata.get('budget')}{C_RST}")
        elif kind == "wall_time_wrap_up":
            print(f"  {C_DIM}↪ four fifths of the time budget spent — asking "
                  f"for a landing{C_RST}")
        elif kind == "compaction_failed":
            print(f"  {C_DIM}↪ the context could not be compacted "
                  f"({metadata.get('reason', '')[:90]}) — later rounds will "
                  f"carry the full history{C_RST}")
        elif kind == "empty_final_synthesis":
            print(f"  {C_DIM}↪ no conclusion from the model — reporting "
                  f"what was found{C_RST}")
        elif kind == "clauses_unaddressed":
            missing = metadata.get("missing") or []
            print(f"  {C_DIM}↪ {len(missing)} of "
                  f"{metadata.get('carried', 0)} established clauses not "
                  f"addressed — asking for them{C_RST}")
        elif kind == "next_work_item":
            print(f"  {C_DIM}↪ that change is finished — pointing at the next "
                  f"open requirement{C_RST}")
        elif kind == "validation_owed":
            print(f"  {C_DIM}↪ source changed and its test not written yet — "
                  f"asking for the validation{C_RST}")
        elif kind == "build_broken_work_item":
            print(f"  {C_DIM}↪ build down, nothing proved — sending it back "
                  f"to the work item that broke it{C_RST}")
        elif kind == "contract_closed":
            print(f"  {C_DIM}↪ every carried requirement closed and covered — "
                  f"asking it to land{C_RST}")
        elif kind == "plan_owed":
            print(f"  {C_DIM}↪ both sides read and nothing planned — asking "
                  f"for the plan{C_RST}")
        elif kind == "exploration_without_evidence":
            print(f"  {C_DIM}↪ the last few calls established nothing new — "
                  f"asking for a synthesis ({metadata.get('phase', '')})"
                  f"{C_RST}")
        elif kind == "write_request_unanswered":
            print(f"  {C_DIM}↪ nothing was changed — asking for the edit"
                  f"{C_RST}")
        elif kind == "project_build_failed":
            print(f"  {C_DIM}↪ the change does not survive "
                  f"`{metadata.get('command', '')[:52]}` — asking for a fix"
                  f"{C_RST}")
        elif kind == "work_order_sections_skipped":
            print(f"  {C_DIM}↪ work order sections not done "
                  f"({', '.join(metadata.get('sections') or [])}) — "
                  f"asking for them{C_RST}")
        elif kind == "standard_evidence_injected":
            # The opening retrieval and the boundary bootstrap are the same
            # call at two moments, and they must not be announced the same
            # way: the opening runs BEFORE the model has said anything, so
            # "the answer cited the standard without reading it" describes a
            # failure that has not happened -- and on a good turn it was the
            # only thing the line ever said.

            if metadata.get("origin") == "OPENING_RETRIEVAL":
                print(f"  {C_DIM}↪ reading the bound standard before "
                      f"answering — {metadata.get('tool_name')}{C_RST}")
            else:
                print(f"  {C_DIM}↪ the answer cited the standard without "
                      f"reading it — {metadata.get('tool_name')} run for it"
                      f"{C_RST}")
        elif kind == "replay_result_divergence":
            # The first divergence is the finding: where the replay's call
            # stopped matching the recording -- its position, tool and id,
            # and the kind of gap. No result, no argument travels here.
            print(f"  {C_DIM}↪ replay diverged at call {metadata.get('position')} "
                  f"({metadata.get('category')}) — {metadata.get('tool')} "
                  f"[{metadata.get('call_id')}]; the recording's result was "
                  f"not reproduced{C_RST}")
        elif kind == "replay_result_unavailable":
            # An old recording that holds no comparable result: the absence
            # of proof, said once and never read as agreement.
            print(f"  {C_WARN}⚠ replay comparison unavailable at call "
                  f"{metadata.get('position')} ({metadata.get('category')}) — "
                  f"{metadata.get('tool')} [{metadata.get('call_id')}]: no "
                  f"recorded result to check against{C_RST}")
        elif kind == "tool_exception":
            tool_result(str(metadata.get("error_summary") or "tool failed"))
            print()


def render_md(text):
    """Light terminal markdown rendering: bold, colored inline code,
    bold headers, code blocks with a side bar."""
    out = []
    in_code = False

    for line in text.split("\n"):
        stripped = line.strip()

        if stripped.startswith("```"):
            in_code = not in_code
            continue

        if in_code:
            out.append(f"  {C_DIM}│{C_RST} {C_CODE}{line}{C_RST}")
            continue

        l = re.sub(r"^#{1,4}\s+(.*)", f"{C_BOLD}\\1{C_RST}", line)
        l = re.sub(r"\*\*(.+?)\*\*", f"{C_BOLD}\\1{C_RST}", l)
        l = re.sub(r"`([^`]+)`", f"{C_CODE}\\1{C_RST}", l)
        out.append(l)

    return "\n".join(out)



def runtime_tool_log(task_result):
    """How much the turn managed to do before it failed — one number, safely."""
    result = getattr(task_result, "agent_result", None)

    return getattr(result, "tool_log", ()) or ()


def print_assistant(text):
    """Assistant prose under the interactive heading; legacy bullets for pipes."""
    text = render_md(text.strip())
    close_tool_block()

    if not text:
        print(f"{C_DIM}⏺ (no response){C_RST}")
        return

    if interactive_chat():
        print(text)
        return

    lines = text.split("\n")
    print(f"{C_BOLD}⏺{C_RST} {lines[0]}")

    for l in lines[1:]:
        print(f"  {l}")


# A run of tool calls reads as one block: a line per call, nothing between
# them, and a result only when it is not the expected one. The block is closed
# by a blank line before whatever is printed next.

_TOOL_BLOCK = {"open": False}


def tool_step(name, arg, color=C_OK):
    """One call of a run: its header, set against the previous one."""

    if not _TOOL_BLOCK["open"]:
        print()

    _TOOL_BLOCK["open"] = True
    tool_use(name, arg, color=color)


def tool_step_result(text):
    """What a call of a run came to, when that is worth a line: a success is
    not, the next header says it."""

    if text:
        tool_result(text)


def close_tool_block():
    if _TOOL_BLOCK["open"]:
        _TOOL_BLOCK["open"] = False
        print()


def tool_use(name, arg, color=C_OK):
    """Tool-use header: ⏺ Bash(command)"""
    arg = arg if vlen(arg) <= 90 else arg[:87] + "…"

    with terminal_output():
        if interactive_chat() and color not in (C_WARN, C_ERR):
            line = f"  ⎿ {name}: {arg}"
            if _chat_colors() is not None:
                line = f"{C_DIM}{line}{C_RST}"
            print(line, flush=True)
        else:
            print(f"{color}⏺{C_RST} {C_BOLD}{name}{C_RST}({arg})", flush=True)


def tool_result(text, max_lines=8):
    """Tool result indented under ⎿ , truncated Claude Code style."""

    # An empty result is a result: "" rstripped and split is [""], which is
    # truthy, so the (empty) fallback never fired and a bare ⎿ was printed.

    lines = [line for line in (text or "").rstrip().split("\n")] or ["(empty)"]

    if lines == [""]:
        lines = ["(empty)"]

    with terminal_output():
        for i, l in enumerate(lines[:max_lines]):
            pfx = "⎿  " if i == 0 else "   "
            l = l if len(l) <= 160 else l[:157] + "…"
            print(f"  {C_DIM}{pfx}{l}{C_RST}")

        if len(lines) > max_lines:
            print(f"  {C_DIM}   … +{len(lines) - max_lines} lines{C_RST}")

        sys.stdout.flush()


def show_web_sources(result, max_sources=5):
    """Claude Code-style web source listing: title + URL per result."""
    shown = 0
    first = True

    for line in result.split("\n"):
        s = line.strip()

        if s.startswith("[") and shown < max_sources:
            pfx = "⎿  " if first else "   "
            first = False
            print(f"  {C_DIM}{pfx}{s[s.index(']')+1:].strip()}{C_RST}")
        elif s.startswith("http") and shown < max_sources:
            print(f"     {C_TOOL}{s}{C_RST}")
            shown += 1

    if shown == 0:
        tool_result(result, max_lines=4)
    else:
        total = result.count("\nhttp") + result.count("    http")

        if total > max_sources:
            print(f"  {C_DIM}   … +{total - max_sources} sources{C_RST}")

def show_diff(old_text, new_text, max_lines=14):
    """Show the lines that actually CHANGED.

    Printing the head of old_text and then the head of new_text is not a diff.
    When the edit lands past the cut -- an #include inserted below six
    unchanged ones -- both sides render identically and the user reads
    "OK: updated" under a diff showing no change at all. That is unreviewable
    in auto mode, where the diff is the only thing standing between the model
    and the file.

    An edit whose sides are identical is reported as such rather than drawn as
    a change: a no-op edit is worth seeing, not hiding.
    """
    old, new = old_text.split("\n"), new_text.split("\n")
    rows = []

    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(
            None, old, new, autojunk=False).get_opcodes():
        if tag == "equal":
            continue

        rows += [("-", C_ERR, l) for l in old[i1:i2]]
        rows += [("+", C_OK, l) for l in new[j1:j2]]

    if not rows:
        print(f"  {C_DIM}⎿  (no change: old and new text are identical){C_RST}")
        return

    for i, (sign, color, l) in enumerate(rows[:max_lines]):
        pfx = "⎿  " if i == 0 else "   "
        print(f"  {C_DIM}{pfx}{C_RST}{color}{sign} {l[:150]}{C_RST}")

    if len(rows) > max_lines:
        print(f"  {C_DIM}   … +{len(rows) - max_lines} more changed lines{C_RST}")


DIFF_HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+\d+(?:,\d+)? @@", re.M)


def looks_like_diff(text):
    """True if text is a unified diff (hunk header, or ---/+++ file headers)."""

    if not text:
        return False

    if DIFF_HUNK_RE.search(text):
        return True

    return text.lstrip().startswith("--- ") and "\n+++ " in text


def render_diff(diff_text, max_lines=60):
    """Print a unified diff Claude Code style: + green, - red, @@ cyan,
    file headers and context dim."""
    lines = diff_text.split("\n")

    for n, ln in enumerate(lines):
        if n >= max_lines:
            print(f"  {C_DIM}   … (+{len(lines) - n} more diff lines){C_RST}")
            break

        pfx = "⎿  " if n == 0 else "   "
        body = ln[:200]

        if ln.startswith(("+++", "---")):
            print(f"  {C_DIM}{pfx}{body}{C_RST}")
        elif ln.startswith("@@"):
            print(f"  {C_DIM}{pfx}{C_RST}{C_TOOL}{body}{C_RST}")
        elif ln.startswith("+"):
            print(f"  {C_DIM}{pfx}{C_RST}{C_OK}{body}{C_RST}")
        elif ln.startswith("-"):
            print(f"  {C_DIM}{pfx}{C_RST}{C_ERR}{body}{C_RST}")
        else:
            print(f"  {C_DIM}{pfx}{body}{C_RST}")
