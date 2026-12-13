"""H7: bounded, advisory memory of observed coding trajectories.

No model-generated lesson is promoted to fact. The existing raw audit and
training datasets remain separate. A previous observation is never current
verification, permission, or an instruction to execute a command.
"""
from __future__ import annotations

from contextlib import contextmanager
import hashlib
import json
import os
import re
import sqlite3
import stat

from learning.causal_review import possibly_masked

SCHEMA_VERSION = 1
MAX_TOKENS = 64
MAX_EPISODES = 128
MAX_CANDIDATES = 3
MAX_SCRIPT_BYTES = 1024 * 1024
MAX_RECALL = 2
MIN_SIMILARITY = 0.18
COUNTS = ("actions", "terminal", "refused", "incomplete", "masked",
          "actual_nonzero", "actual_zero", "mutations", "relevant_verification",
          "model_calls")
REASONS = frozenset(("completed", "refusal", "model_failure", "invalid_turn",
    "round_budget_exhausted", "tool_budget_exhausted", "interrupted",
    "runtime_failure", "stalled", "budget_exhausted"))
VERDICTS = frozenset(("NO_CHANGE", "UNVERIFIED", "VERIFIED"))
TASK_STATUSES = frozenset(("completed", "failed", "interrupted", "blocked", "budget_exhausted"))
STOP = frozenset(("the and for from with that this then into when what where "
    "which would should could please task check run use not you your are was "
    "were has have had all can will does did only also now than its "
    "les des une dans pour avec sur est sont pas cette ces que qui aux "
    "par puis faire svp donc plus").split())
HEX = re.compile(r"[0-9a-f]{64}")
ID = re.compile(r"[A-Za-z0-9_-]{1,128}")
PART = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,79}")
SENSITIVE = ("secret", "credential", "token", "passwd", "password", "private-key",
             "id_rsa", "id_ed25519", "auth-key")


def _digest(value):
    return hashlib.sha256(value.encode("utf-8")).hexdigest()


def _request_digests(request):
    # Bound work as well as persisted size. Digests are not encryption:
    # common words can be guessed, so never call this anonymization.
    words = re.findall(r"[a-z0-9]{3,80}", request[:16384].lower())
    return sorted({_digest(w) for w in words if w not in STOP})[:MAX_TOKENS]


def _safe_relative(path):
    return (isinstance(path, str) and len(path) <= 240 and path.endswith(".sh")
            and 1 <= len(path.split("/")) <= 12
            and all(PART.fullmatch(p) and not any(s in p.lower() for s in SENSITIVE)
                    for p in path.split("/")))


def _fingerprint(root, relative):
    """Fingerprint a bounded regular file, without following path symlinks.

    This is the file at observation/recall time, not an execution attestation.
    Directory-relative opens avoid following a swapped symlink. No bytes are
    retained or sent to the model.
    """
    if not _safe_relative(relative):
        return None
    directory = fd = None
    try:
        directory = os.open(os.path.realpath(root), os.O_RDONLY | os.O_DIRECTORY)
        parts = relative.split("/")
        for part in parts[:-1]:
            child = os.open(part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW,
                            dir_fd=directory)
            os.close(directory)
            directory = child
        fd = os.open(parts[-1], os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK,
                     dir_fd=directory)
        before = os.fstat(fd)
        if not stat.S_ISREG(before.st_mode) or before.st_size > MAX_SCRIPT_BYTES:
            return None
        digest = hashlib.sha256()
        total = 0
        while True:
            block = os.read(fd, min(65536, MAX_SCRIPT_BYTES + 1 - total))
            if not block:
                break
            total += len(block)
            if total > MAX_SCRIPT_BYTES:
                return None
            digest.update(block)
        after = os.fstat(fd)
        if (total != before.st_size or
                (before.st_size, before.st_mtime_ns, before.st_ctime_ns) !=
                (after.st_size, after.st_mtime_ns, after.st_ctime_ns)):
            return None
        return digest.hexdigest()
    except (OSError, ValueError):
        return None
    finally:
        if fd is not None:
            os.close(fd)
        if directory is not None:
            os.close(directory)


class EpisodeCollector:
    def __init__(self, root, request, strategy_trial=None):
        self.strategy_trial = strategy_trial
        self.root = os.path.realpath(root)
        self.tokens = _request_digests(request)
        self.counts = dict.fromkeys(COUNTS, 0)
        self.candidates = {}

    def observe(self, item, *, changed, verified, generation_before, generation_after):
        if self.strategy_trial is not None:
            self.strategy_trial.observe(item, changed=changed,
                                        generation_before=generation_before,
                                        generation_after=generation_after)
        c = self.counts
        c["actions"] += 1
        mutated = changed or generation_after != generation_before
        c["mutations"] += bool(mutated)
        terminal = item.name == "terminal"
        c["terminal"] += terminal
        if item.refused:
            c["refused"] += 1
            return
        if not terminal:
            c["relevant_verification"] += bool(verified)
            return
        meta = item.metadata or {}
        code = item.exit_code
        if (item.timed_out or meta.get("causal_executed") is not True
                or type(code) is not int or not 0 <= code <= 255):
            c["incomplete"] += 1
            return
        if possibly_masked(item):
            c["masked"] += 1
            return
        c["actual_zero" if code == 0 else "actual_nonzero"] += 1
        c["relevant_verification"] += bool(verified and code == 0)
        command = item.command or ""
        if (mutated or meta.get("causal_at_root") is not True
                or not command.startswith("./")):
            return
        relative = command[2:]
        if (not _safe_relative(relative) or
                (relative not in self.candidates and len(self.candidates) >= MAX_CANDIDATES)
                or not isinstance(item.call_id, str) or not ID.fullmatch(item.call_id)):
            return
        fingerprint = _fingerprint(self.root, relative)
        if fingerprint is not None:
            self.candidates[relative] = {"path": relative, "sha256": fingerprint,
                                        "exit_code": code, "action_id": item.call_id}

    def finish(self, *, task_id, reason, verdict, model_calls, task_status=None):
        status = task_status or (reason if reason in TASK_STATUSES else "failed")
        episode = {"schema_version": SCHEMA_VERSION, "task_id": task_id,
                   "token_digests": self.tokens, "reason": reason, "verdict": verdict,
                   "task_status": status, "counts": {**self.counts, "model_calls": model_calls},
                   "candidates": list(self.candidates.values())
                   if reason == status == "completed" else []}
        if self.strategy_trial is not None:
            episode["strategy_trial"] = self.strategy_trial.finish(status=status, reason=reason)
        return episode


def _valid(episode):
    """Validate even data read from disk; render only bounded typed fields."""
    if not isinstance(episode, dict) or type(episode.get("schema_version")) is not int or episode["schema_version"] != SCHEMA_VERSION:
        return False
    task = episode.get("task_id")
    tokens = episode.get("token_digests")
    c = episode.get("counts")
    candidates = episode.get("candidates")
    reason, verdict = episode.get("reason"), episode.get("verdict")
    status = episode.get("task_status")
    if (not isinstance(task, str) or not ID.fullmatch(task)
            or not isinstance(reason, str) or reason not in REASONS
            or not isinstance(verdict, str) or verdict not in VERDICTS
            or not isinstance(status, str) or status not in TASK_STATUSES
            or not isinstance(tokens, list) or len(tokens) > MAX_TOKENS
            or not all(isinstance(t, str) and HEX.fullmatch(t) for t in tokens)
            or len(set(tokens)) != len(tokens)
            or not isinstance(c, dict) or set(c) != set(COUNTS)
            or not all(type(v) is int and 0 <= v <= 10_000_000 for v in c.values())
            or any(c[k] > c["actions"] for k in ("terminal", "refused", "mutations", "relevant_verification"))
            or sum(c[k] for k in ("incomplete", "masked", "actual_zero", "actual_nonzero")) > c["terminal"]
            or not isinstance(candidates, list) or len(candidates) > MAX_CANDIDATES
            or (reason != "completed" or status != "completed") and candidates):
        return False
    for item in candidates:
        if not isinstance(item, dict) or set(item) != {"path", "sha256", "exit_code", "action_id"}:
            return False
        if (not _safe_relative(item["path"])
                or not isinstance(item["sha256"], str) or not HEX.fullmatch(item["sha256"])
                or type(item["exit_code"]) is not int or not 0 <= item["exit_code"] <= 255
                or not isinstance(item["action_id"], str) or not ID.fullmatch(item["action_id"])):
            return False
    fields = {"schema_version", "task_id", "token_digests", "reason",
              "verdict", "task_status", "counts", "candidates"}
    if "strategy_trial" in episode:
        from learning.strategy_learning import valid_trial
        return set(episode) == fields | {"strategy_trial"} and valid_trial(episode["strategy_trial"], episode)
    return set(episode) == fields


class EpisodeStore:
    """Local SQLite; no Chroma, no model calls, no eager I/O in constructor."""
    def __init__(self, db_path):
        self.db_path = os.path.abspath(db_path)

    @contextmanager
    def _connection(self):
        os.makedirs(os.path.dirname(self.db_path), exist_ok=True)
        try:
            fd = os.open(self.db_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        except FileExistsError:
            pass
        else:
            os.close(fd)
        db = sqlite3.connect(self.db_path, timeout=1.0)
        try:
            db.execute("""CREATE TABLE IF NOT EXISTS episodes (
                seq INTEGER PRIMARY KEY, workspace TEXT NOT NULL,
                task TEXT NOT NULL, body TEXT NOT NULL, UNIQUE(workspace, task))""")
            db.execute("CREATE INDEX IF NOT EXISTS episodes_workspace ON episodes(workspace, seq)")
            with db:
                yield db
        finally:
            db.close()

    def record(self, root, episode):
        if not _valid(episode):
            return False
        workspace = _digest(os.path.realpath(root))
        with self._connection() as db:
            cursor = db.execute("INSERT OR IGNORE INTO episodes(workspace,task,body) VALUES(?,?,?)",
                                (workspace, episode["task_id"], json.dumps(episode, separators=(",", ":"))))
            if not cursor.rowcount:
                return False
            db.execute("""DELETE FROM episodes WHERE workspace=? AND seq NOT IN
                (SELECT seq FROM episodes WHERE workspace=? ORDER BY seq DESC LIMIT ?)""",
                       (workspace, workspace, MAX_EPISODES))
        return True

    def recent(self, root, limit=MAX_EPISODES):
        """Validated recent observations, scoped to the exact workspace."""
        workspace = _digest(os.path.realpath(root))
        with self._connection() as db:
            rows = db.execute("SELECT body FROM episodes WHERE workspace=? ORDER BY seq DESC LIMIT ?",
                              (workspace, min(MAX_EPISODES, max(1, int(limit))))).fetchall()
        episodes = []
        for (body,) in rows:
            if not isinstance(body, str) or len(body) > 16384:
                continue
            try:
                episode = json.loads(body)
            except (ValueError, RecursionError):
                continue
            if _valid(episode):
                episodes.append(episode)
        return episodes

    def recall(self, root, request):
        wanted = set(_request_digests(request))
        if len(wanted) < 2:
            return ""
        scored = []
        for episode in self.recent(root):
            previous = set(episode["token_digests"])
            shared = len(wanted & previous)
            score = shared / len(wanted | previous)
            # A concise follow-up can name the same task without repeating
            # the original long instructions. Require at least three shared
            # tokens and substantial coverage of the new request.
            coverage = shared / len(wanted)
            if shared >= 3 and coverage >= 0.6:
                score = max(score, 0.6 * coverage)
            if shared >= 2 and score >= MIN_SIMILARITY:
                scored.append((score, episode))
        scored.sort(key=lambda pair: pair[0], reverse=True)
        selected = [e for _, e in scored[:MAX_RECALL]]
        # A close but uninformative episode must not crowd out a reusable
        # direct observation. Reserve one slot for a still-current script
        # from a relevant episode, without treating its exit as a reward.
        def has_candidate(e):
            return any(_fingerprint(root, c["path"]) == c["sha256"]
                       for c in e["candidates"])
        if selected and not any(has_candidate(e) for e in selected):
            for _, episode in scored[MAX_RECALL:12]:
                if has_candidate(episode):
                    selected[-1] = episode
                    break
        return self._render(root, selected)

    def inspect(self, root, limit=5):
        return self._render(root, self.recent(root, limit)) or "(no recorded trajectories)"

    @staticmethod
    def _render(root, selected):
        lines = []
        for e in selected:
            c = e["counts"]
            lines.append(f"- Past task {e['task_id']} ({e['task_status']}, stop {e['reason']}; core verdict {e['verdict']}): "
                         f"{c['actions']} actions, {c['model_calls']} completed model calls, "
                         f"{c['terminal']} terminal, {c['refused']} refused, "
                         f"{c['incomplete']} incomplete, {c['masked']} masked, "
                         f"{c['actual_nonzero']} observed nonzero and {c['actual_zero']} zero exits, "
                         f"{c['mutations']} observed mutation actions, {c['relevant_verification']} relevant check passes.")
            for candidate in e["candidates"]:
                if _fingerprint(root, candidate["path"]) == candidate["sha256"]:
                    lines.append(f"  Prior direct invocation ./{candidate['path']} exited "
                                 f"{candidate['exit_code']} (action {candidate['action_id']}); "
                                 "current script fingerprint matches the post-call observation.")
        if not lines:
            return ""
        # Fixed advice derived from observed failure modes, not from model prose.
        if any(e["counts"]["masked"] for e in selected):
            lines.append("Prior status masking was observed: prefer the direct check without a "
                         "pipeline or trailing echo. A captured status must be the actual tool exit.")
        if any(e["counts"]["refused"] or e["counts"]["incomplete"] for e in selected):
            lines.append("Prior refusals or incomplete executions were observed: separate the "
                         "execution boundary from the source diagnostic before changing code.")
        return ("Past trajectory observations (advisory only):\n" + "\n".join(lines)
                + "\nThese are not current evidence or execution authorization. A nonzero exit "
                  "is an observed status, not necessarily a failed task; a completed task "
                  "does not establish correctness. Inspect relevant scripts and revalidate "
                  "under current conditions; do not repeat a prior command merely because it is listed.")


def finalize_context(context, result, status):
    """Record once at the actual task boundary, including deferred CLI turns."""
    collector = getattr(context, "trajectory_learning_collector", None)
    store = getattr(context, "trajectory_learning_store", None)
    if collector is None or store is None:
        return
    # Never record a second time for a controller wrapping a direct run.
    context.trajectory_learning_collector = None
    try:
        verdict = getattr(getattr(context, "core_verdict", None), "state", "UNVERIFIED")
        episode = collector.finish(task_id=context.task_id, reason=result.terminal_reason.value,
                                   verdict=verdict, model_calls=collector.counts["model_calls"],
                                   task_status=status)
        if (episode["counts"]["actions"] or "strategy_trial" in episode) and store.record(context.project_root, episode):
            context.observer.notice("trajectory_learning_recorded", {
                "actions": episode["counts"]["actions"], "reason": episode["reason"]})
    except Exception as exc:
        context.observer.notice("trajectory_learning_error", {
            "stage": "record", "error_category": type(exc).__name__})
