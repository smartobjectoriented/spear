# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""Controller-side GitLab merge request status and merge adapter.

Operator setup (all operator-only, never model-provided):

* ``SPEAR_GITLAB_PROJECT``  the single project this adapter may touch,
  e.g. ``mecatronyx/opencnc/opencn-ng``. It is URL-encoded into the API
  path; nothing else names a project.
* ``SPEAR_GITLAB_TOKEN`` or ``SPEAR_GITLAB_TOKEN_FILE``. A PROJECT ACCESS
  TOKEN with the ``api`` scope, limited role (Developer), is the intended
  credential: it cannot reach projects it was not granted. Keep it in a
  private file OUTSIDE the corpus (chmod 600, not readable by tools), and
  never paste it into a chat message.
* ``SPEAR_GITLAB_BASE_URL``  optional; must be a strict HTTPS base with a
  path (e.g. ``https://gitlab.example.com/api/v4``). Defaults to the
  fixed ``https://gitlab.com/api/v4``. A plain-HTTP or
  query/fragment-bearing base is rejected at construction time.

* ``merge()`` refuses unless the pipeline for the exact head SHA succeeded
  and GitLab's own ``detailed_merge_status`` says the request is mergeable;
  approvals, conflicts, CI and branch protection are never bypassed by
the ordinary merge. The explicit operator-only merge_skip_ci exception
may temporarily relax the single project CI requirement, with restoration
verified before reporting success. Other GitLab merge checks still apply.
* ``merge_skip_ci()`` is the operator-only CI exception: same binding,
  SHA and branch/target checks, but the merge proceeds when the only
  blocker is the pipeline requirement, and the project's
  ``only_allow_merge_if_pipeline_succeeds`` setting is relaxed for the
  merge and always restored afterwards -- even on an ambiguous network
  error -- because leaving it relaxed silently would be the real harm.

Safety properties enforced here:

* The token is only ever sent as the ``PRIVATE-TOKEN`` request header. It
  is never placed in a URL, argv, a subprocess environment, a model-facing
  message, or an error string. Error messages are fixed, sanitized text;
  raw response bodies and headers are never returned or logged.
* Requests go only to URLs built from the configured base URL, the
  configured project and the merge request iid. There is no way to ask
  this module for an arbitrary endpoint.
* Transport is ``urllib`` with a fixed timeout, a bounded response size,
  an HTTPS-only guard, and a redirect handler that refuses to follow.
* ``merge()`` re-reads the merge request after the API accepted the merge
  and reports what the merge request actually is; HTTP acceptance alone
  is never reported as a merge.
* Preconditions that fail (missing pipeline, non-successful pipeline,
  draft, wrong target, stale SHA, ...) raise ``GitLabMRBlocked`` with
  actionable text. Nothing is retried after a mutation.

Mode policy for ``merge()`` (the caller, e.g. the registry, supplies the
session mode and the dedicated capability):

* ``no_network`` or ``Mode.SAFE``  -> ``GitLabMRDenied`` (deny).
* ``Mode.ASK``  -> requires ``operator_confirmed=True``; the module never
  confirms on its own.
* ``Mode.AUTO`` -> requires the dedicated merge capability flag; generic
  remote write authorization is not enough.

``status()`` also honors ``no_network``.
"""

from __future__ import annotations

import enum
import json
import os
import re
import socket
import urllib.error
import urllib.parse
import urllib.request

DEFAULT_BASE_URL = "https://gitlab.com/api/v4"
ALLOWED_DEFAULT_HOST = "gitlab.com"
REQUEST_TIMEOUT_SECONDS = 15.0
MAX_RESPONSE_BYTES = 256 * 1024
MAX_TOKEN_FILE_BYTES = 4096

_SHA_RE = re.compile(r"\A[0-9a-fA-F]{40}\Z")
_PROJECT_RE = re.compile(
    r"\A[A-Za-z0-9][A-Za-z0-9_.-]*(?:/[A-Za-z0-9][A-Za-z0-9_.-]*)+\Z"
)
_SOURCE_BRANCH_PREFIXES = ("feature/", "fix/", "feat/")
_OPEN_STATES = ("opened", "open")
_MERGEABLE_STATUSES = ("can_be_merged", "mergeable")

# The detailed merge statuses that mean "the only thing standing between
# this merge request and the merge is the pipeline requirement": the
# request is otherwise mergeable, but GitLab reports CI as the blocker
# (``ci_still_running`` while the pipeline runs) or the project demands a
# successful pipeline (``ci_must_pass``). Both are the CI exception's
# scope; every other non-mergeable status is a refusal, never a waiver.
_CI_ONLY_BLOCKED_STATUSES = ("ci_still_running", "ci_must_pass")

# Bounded, short polling for GitLab's asynchronous merge-status
# recomputation after the CI setting was relaxed: a few seconds, not a
# wait for CI itself.
MERGEABLE_POLL_ATTEMPTS = 6
MERGEABLE_POLL_INTERVAL_SECONDS = 0.5

_TARGET_BRANCH = "main"


class GitLabMRError(Exception):
    """Sanitized adapter failure; the message never carries credentials
    or a raw response body."""


class GitLabMRConfigError(GitLabMRError):
    """Missing or invalid operator configuration."""


class GitLabMRAuthError(GitLabMRError):
    """The GitLab API rejected the configured credentials."""


class GitLabMRDenied(GitLabMRError):
    """The operation is denied by session policy (mode or no-network)."""


class GitLabMRBlocked(GitLabMRError):
    """An actionable precondition failed; nothing was mutated."""


class Mode(enum.Enum):
    """Session execution modes, as supplied by the caller."""

    SAFE = "safe"
    ASK = "ask"
    AUTO = "auto"

    @classmethod
    def parse(cls, value):
        if isinstance(value, cls):
            return value

        try:
            return cls(str(value).strip().lower())
        except ValueError:
            raise GitLabMRDenied(
                "unknown execution mode; merge is denied"
            ) from None


class TransportReply:
    """One HTTP reply: a status code and the raw body bytes."""

    def __init__(self, status: int, body: bytes):
        self.status = int(status)
        self.body = body if isinstance(body, bytes) else bytes(body or b"")

    def json(self):
        if not self.body:
            return {}

        try:
            return json.loads(self.body.decode("utf-8"))
        except (UnicodeDecodeError, ValueError):
            raise GitLabMRError(
                "the GitLab API returned a response that is not valid JSON"
            ) from None


class Transport:
    """Interface the client talks to; injectable so tests can mock it."""

    def request(self, method, url, *, headers, body=None,
                timeout=REQUEST_TIMEOUT_SECONDS):
        raise NotImplementedError


class _RefuseRedirect(urllib.request.HTTPRedirectHandler):
    """GitLab API calls must never be redirected; refuse instead."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        raise GitLabMRError(
            "the GitLab API attempted an HTTP redirect; redirects are not "
            "followed"
        )


class UrllibTransport(Transport):
    """Bounded, HTTPS-only stdlib transport."""

    def __init__(self, opener=None):
        self._opener = opener or urllib.request.build_opener(_RefuseRedirect())

    def request(self, method, url, *, headers, body=None,
                timeout=REQUEST_TIMEOUT_SECONDS):
        if not url.startswith("https://"):
            raise GitLabMRError("only HTTPS requests to the GitLab API "
                                "are allowed")

        request = urllib.request.Request(url, data=body, method=method)

        for name, value in headers.items():
            request.add_header(name, value)

        try:
            with self._opener.open(request, timeout=timeout) as response:
                data = response.read(MAX_RESPONSE_BYTES + 1)
                status = getattr(response, "status", None) or response.code
        except urllib.error.HTTPError as exc:
            # Surface the status to the client, which maps it to a
            # sanitized error; the (bounded) body is discarded, never
            # returned or logged.
            try:
                exc.read(MAX_RESPONSE_BYTES + 1)
            except OSError:
                pass

            return TransportReply(exc.code, b"")
        except (urllib.error.URLError, socket.timeout, OSError):
            raise GitLabMRError(
                "network failure while contacting the GitLab API"
            ) from None

        if len(data) > MAX_RESPONSE_BYTES:
            raise GitLabMRError(
                "the GitLab API response exceeds the size limit"
            )

        return TransportReply(status, data)


def _http_error(status: int) -> GitLabMRError:
    """Map an HTTP status to fixed, sanitized text (status code only)."""
    if status in (401, 403):
        return GitLabMRAuthError(
            f"the GitLab API rejected the configured credentials "
            f"(HTTP {status})"
        )

    if status == 404:
        return GitLabMRBlocked(
            "the configured project or merge request was not found "
            "(HTTP 404)"
        )

    if status in (405, 406, 409, 412, 422):
        return GitLabMRBlocked(
            f"the GitLab API refused the merge request operation "
            f"(HTTP {status})"
        )

    return GitLabMRError(f"the GitLab API returned an error (HTTP {status})")


def _validate_project(project) -> str:
    if not isinstance(project, str):
        raise GitLabMRConfigError("the GitLab project must be a string")

    project = project.strip()

    if not _PROJECT_RE.match(project):
        raise GitLabMRConfigError(
            "SPEAR_GITLAB_PROJECT must be a GitLab project path of the "
            "form group/project (e.g. mecatronyx/opencnc/opencn-ng)"
        )

    return project


def _validate_base_url(base_url) -> str:
    if not isinstance(base_url, str) or not base_url.strip():
        return DEFAULT_BASE_URL

    base_url = base_url.strip()
    parts = urllib.parse.urlsplit(base_url)

    if parts.scheme != "https":
        raise GitLabMRConfigError(
            "SPEAR_GITLAB_BASE_URL must use the https scheme"
        )

    if not parts.netloc or parts.username or parts.password:
        raise GitLabMRConfigError(
            "SPEAR_GITLAB_BASE_URL must be a bare HTTPS host with a path"
        )

    if parts.query or parts.fragment:
        raise GitLabMRConfigError(
            "SPEAR_GITLAB_BASE_URL must not carry a query or fragment"
        )

    if not parts.path.strip("/"):
        raise GitLabMRConfigError(
            "SPEAR_GITLAB_BASE_URL must include an API path such as "
            "/api/v4"
        )

    return base_url.rstrip("/")


def _validate_iid(iid) -> int:
    if isinstance(iid, bool) or not isinstance(iid, int) or iid < 1:
        raise ValueError("the merge request iid must be a positive integer")

    return iid


def _validate_sha(sha) -> str:
    if not isinstance(sha, str) or not _SHA_RE.match(sha):
        raise ValueError(
            "the expected merge request SHA must be a full 40-character "
            "hex string"
        )

    return sha.lower()


def _safe_str(value, limit=200):
    """One API string on its way to the model or the audit trail.

    Sanitized, not merely truncated: control characters become spaces so a
    branch or status field cannot carry escape sequences into the terminal,
    and the result is length-bounded.
    """
    if value is None:
        return None

    text = re.sub(r"[\x00-\x1f\x7f]", " ", str(value))[:limit]

    return text.strip() or None


def _safe_sha(value):
    if isinstance(value, str) and _SHA_RE.match(value):
        return value.lower()

    return None


def _safe_web_url(value, base_url):
    """Only surface a web URL that is plainly an HTTPS link to the API
    host; anything else is dropped. A URL carrying credentials in its
    userinfo, or a query or fragment, is dropped too: the only URLs that
    may appear in output are clean, host-checked links."""
    if not isinstance(value, str) or not value:
        return None

    parts = urllib.parse.urlsplit(value)

    if parts.scheme != "https" or not parts.netloc:
        return None

    if parts.username or parts.password:
        return None

    if parts.query or parts.fragment:
        return None

    allowed_hosts = {
        urllib.parse.urlsplit(base_url).netloc,
        ALLOWED_DEFAULT_HOST,
    }

    if parts.netloc not in allowed_hosts:
        return None

    return value[:500]


def _merged_commit_sha(mr):
    """The commit a merge produced, from the field GitLab actually sets.

    ``merge_commit_sha`` is the real field; ``merged_commit_sha`` is kept
    accepted so an older fixture or a renamed API keeps working.
    """
    for key in ("merge_commit_sha", "merged_commit_sha"):
        sha = _safe_sha(mr.get(key))

        if sha:
            return sha

    return None


def _pipeline_of(mr):
    pipeline = mr.get("head_pipeline") or mr.get("pipeline")

    return pipeline if isinstance(pipeline, dict) else None


def _authorize_merge(mode, operator_confirmed, capability, no_network):
    mode = Mode.parse(mode)

    if no_network:
        raise GitLabMRDenied(
            "merge is denied because network access is disabled "
            "(no-network mode)"
        )

    if mode is Mode.SAFE:
        raise GitLabMRDenied("merge is denied in safe mode")

    if mode is Mode.ASK and not operator_confirmed:
        raise GitLabMRDenied(
            "merge requires explicit operator confirmation in ask mode; "
            "the adapter never confirms on its own"
        )

    if mode is Mode.AUTO and not capability:
        raise GitLabMRDenied(
            "merge in auto mode requires the dedicated GitLab merge "
            "capability; generic remote write authorization is not "
            "sufficient"
        )


class GitLabMRClient:
    """Reads merge request state and merges, against one configured
    GitLab project only."""

    def __init__(self, *, project, token, base_url=DEFAULT_BASE_URL,
                 transport=None):
        self._project = _validate_project(project)
        token = token.strip() if isinstance(token, str) else ""

        if not token:
            raise GitLabMRConfigError(
                "no GitLab token configured; set SPEAR_GITLAB_TOKEN or "
                "SPEAR_GITLAB_TOKEN_FILE"
            )

        self._token = token
        self._base = _validate_base_url(base_url)
        self._transport = transport or UrllibTransport()

    @classmethod
    def from_env(cls, env=None):
        env = os.environ if env is None else env
        token = str(env.get("SPEAR_GITLAB_TOKEN", "") or "").strip()
        token_file = str(env.get("SPEAR_GITLAB_TOKEN_FILE", "") or "").strip()

        if not token and token_file:
            try:
                # Bounded: the file holds one token. A named pipe, a
                # /proc file or a mistake that makes read() run forever
                # must not hang the handler; MAX_TOKEN_FILE_BYTES is far
                # above any real token.
                with open(token_file, "rb") as handle:
                    data = handle.read(MAX_TOKEN_FILE_BYTES + 1)
            except OSError:
                raise GitLabMRConfigError(
                    "the configured SPEAR_GITLAB_TOKEN_FILE could not be "
                    "read"
                ) from None

            token = data.decode("utf-8", errors="replace").strip()

            if not token or len(data) > MAX_TOKEN_FILE_BYTES:
                raise GitLabMRConfigError(
                    "the configured SPEAR_GITLAB_TOKEN_FILE is empty or "
                    "too large to be a token"
                )

        if not str(env.get("SPEAR_GITLAB_PROJECT", "") or "").strip():
            raise GitLabMRConfigError(
                "SPEAR_GITLAB_PROJECT is not configured"
            )

        return cls(
            project=str(env.get("SPEAR_GITLAB_PROJECT", "")),
            token=token,
            base_url=str(env.get("SPEAR_GITLAB_BASE_URL", "")
                         or DEFAULT_BASE_URL),
        )

    # -- URL construction ------------------------------------------------
    # Only these two shapes exist; there is no arbitrary-endpoint path.

    def _project_url(self):
        encoded = urllib.parse.quote(self._project, safe="")
        return f"{self._base}/projects/{encoded}"

    def _mr_url(self, iid):
        return f"{self._mr_base_url()}{iid}"

    def _mr_base_url(self):
        encoded = urllib.parse.quote(self._project, safe="")
        return f"{self._base}/projects/{encoded}/merge_requests/"

    # -- transport plumbing ----------------------------------------------

    def _headers(self, json_body=False):
        headers = {
            "PRIVATE-TOKEN": self._token,
            "Accept": "application/json",
        }

        if json_body:
            headers["Content-Type"] = "application/json"

        return headers

    def _get_json(self, url):
        reply = self._transport.request(
            "GET", url, headers=self._headers(), timeout=REQUEST_TIMEOUT_SECONDS
        )

        if not 200 <= reply.status < 300:
            raise _http_error(reply.status)

        payload = reply.json()

        if not isinstance(payload, dict):
            raise GitLabMRError(
                "the GitLab API returned an unexpected response shape"
            )

        return payload

    def _get_mr(self, iid):
        return self._get_json(self._mr_url(iid))

    # -- public operations -----------------------------------------------

    def status(self, iid, *, no_network=False):
        """Return a sanitized view of merge request ``iid``."""
        if no_network:
            raise GitLabMRDenied(
                "merge request status was not fetched because network "
                "access is disabled (no-network mode)"
            )

        iid = _validate_iid(iid)
        return self._mr_view(self._get_mr(iid))

    def checks(self, iid, *, no_network=False):
        if no_network:
            raise GitLabMRDenied("network access disabled")
        iid = _validate_iid(iid)
        mr = self._get_mr(iid)
        issues = self._check_project_binding(mr, iid)
        if issues:
            raise GitLabMRBlocked("; ".join(issues))
        setting = self._require_ci_setting(self._verified_project_id(mr))
        pipeline = _pipeline_of(mr) or {}
        user = mr.get("user")
        return {
            "ci_required": setting,
            "detailed_merge_status": _safe_str(mr.get("detailed_merge_status")),
            "merge_status": _safe_str(mr.get("merge_status")),
            "has_conflicts": mr.get("has_conflicts") if isinstance(mr.get("has_conflicts"), bool) else None,
            "blocking_discussions_resolved": mr.get("blocking_discussions_resolved") if isinstance(mr.get("blocking_discussions_resolved"), bool) else None,
            "can_merge": user.get("can_merge") if isinstance(user, dict) and isinstance(user.get("can_merge"), bool) else None,
            "pipeline_id": pipeline.get("id") if isinstance(pipeline.get("id"), int) else None,
            "pipeline_status": _safe_str(pipeline.get("status")),
        }

    def merge(self, iid, expected_sha, *, mode=Mode.SAFE,
              operator_confirmed=False, capability=False,
              no_network=False):
        """Merge merge request ``iid`` only if every GITLAB-MR-01
        precondition holds, then report the merge request's actual state.

        ``expected_sha`` is the full 40-hex head SHA the operator (or an
        earlier status read) verified; it is sent as the GitLab ``sha``
        precondition so a stale read cannot merge the wrong commit.
        Approvals, pipelines, conflicts and branch protection are all
        left for the GitLab server to enforce; this adapter never asks
        for a bypass.

        The CI exception (``--skip-ci`` on the operator command) is a
        separate method, ``merge_skip_ci()``, never a parameter here:
        nothing a model-facing caller supplies can reach it.
        """
        _authorize_merge(mode, operator_confirmed, capability, no_network)
        iid = _validate_iid(iid)
        expected = _validate_sha(expected_sha)
        url = f"{self._mr_base_url()}{iid}/merge"

        before = self._get_mr(iid)
        self._check_merge_preconditions(before, iid, expected)

        body = json.dumps({"sha": expected}).encode("utf-8")
        reply = self._transport.request(
            "PUT", url, headers=self._headers(json_body=True), body=body,
            timeout=REQUEST_TIMEOUT_SECONDS,
        )

        if not 200 <= reply.status < 300:
            raise _http_error(reply.status)

        # The API accepted the request; that is not the merge. Re-read
        # and report what the merge request actually is now.
        after = self._get_mr(iid)
        return self._merge_result(iid, after)

    def merge_skip_ci(self, iid, expected_sha, *, mode=Mode.SAFE,
                      operator_confirmed=False, capability=False,
                      no_network=False, cancel_pending_pipeline_id=None):
        """Operator-only explicit CI exception merge.

        Every merge precondition is re-verified exactly as ``merge()``
        verifies it -- same-project binding, exact head SHA, open
        non-draft feature/fix branch targeting main -- and the merge
        additionally requires that the ONLY blocker to the merge is the
        pipeline requirement: GitLab's ``detailed_merge_status`` must be
        mergeable-or-CI-only, never blocked for approvals, conflicts or
        anything else. A stale pipeline SHA still refuses: the pipeline
        must belong to the exact head SHA, even if its success status is
        waived.

        When the project's ``only_allow_merge_if_pipeline_succeeds``
        setting is true, it is set to false, verified, merged, and then
        ALWAYS restored -- including on ambiguous network errors during
        the temporary disabling, and including when the merge itself
        fails -- because a silently relaxed project setting is the real
        harm this path must not leave behind. A failed restoration is
        surfaced loudly and never swallowed by the merge outcome. If the
        setting was already false, it is never changed.

        This path is reachable only from the operator command: the model
        registry never supplies ``skip_ci``, and the session gates
        (mode, network, capability, ask-mode confirmation) are the same
        ones ``merge()`` enforces.
        """
        _authorize_merge(mode, operator_confirmed, capability, no_network)
        iid = _validate_iid(iid)
        expected = _validate_sha(expected_sha)

        before = self._get_mr(iid)
        self._check_merge_preconditions(
            before, iid, expected, allow_ci_only_blocker=True)

        project_id = self._verified_project_id(before)
        original = self._require_ci_setting(project_id)
        if cancel_pending_pipeline_id is not None:
            # This is a distinct, explicitly selected operator action.
            # Never cancel a running, unrelated or changed pipeline.
            pipeline = _pipeline_of(before) or {}
            user = before.get("user")
            if (original is not False
                    or not self._is_ci_only_blocked(before)
                    or isinstance(cancel_pending_pipeline_id, bool)
                    or not isinstance(cancel_pending_pipeline_id, int)
                    or cancel_pending_pipeline_id < 1
                    or pipeline.get("id") != cancel_pending_pipeline_id
                    or pipeline.get("status") != "pending"
                    or before.get("has_conflicts") is not False
                    or before.get("blocking_discussions_resolved") is not True
                    or not isinstance(user, dict)
                    or user.get("can_merge") is not True):
                raise GitLabMRBlocked(
                    "pending-pipeline cancellation preconditions not met; "
                    "no mutation was made")
            url = f"{self._project_url()}/pipelines/{cancel_pending_pipeline_id}/cancel"
            reply = self._transport.request(
                "POST", url, headers=self._headers(), timeout=REQUEST_TIMEOUT_SECONDS)
            if not 200 <= reply.status < 300:
                raise _http_error(reply.status)
            # A cancellation request is not proof that the pipeline stopped.
            # The following MR reads and server merge check decide.
        relax_needed = bool(original) and self._is_ci_only_blocked(before)

        after = None
        try:
            if relax_needed:
                # Enter the restoration scope BEFORE the first PUT: a
                # timeout can occur after the server has applied it.
                self._set_ci_setting(project_id, False)
                if self._require_ci_setting(project_id) is not False:
                    raise GitLabMRBlocked(
                        "the temporary CI setting could not be verified "
                        "as disabled; merge not attempted"
                    )

            # Require GitLab itself to report mergeable, even when the
            # project setting was already false. Recheck exact head and
            # all other structural conditions on each read.
            candidate = self._wait_for_mergeable(
                iid, expected, allow_ci_only=(not original or relax_needed))
            if self._is_ci_only_blocked(candidate):
                # The detailed status may continue reporting an active
                # pipeline even with the requirement disabled. Ask the
                # normal GitLab merge endpoint to decide, never auto-merge.
                if self._require_ci_setting(project_id) is not False:
                    raise GitLabMRBlocked("CI requirement is not disabled")
                if (candidate.get("has_conflicts") is True
                        or candidate.get("blocking_discussions_resolved") is False
                        or candidate.get("merge_status") == "cannot_be_merged"
                        or (isinstance(candidate.get("user"), dict)
                            and candidate["user"].get("can_merge") is False)):
                    raise GitLabMRBlocked("another GitLab merge check blocks this request")
            self._execute_merge(iid, expected)
            after = self._get_mr(iid)
        finally:
            if relax_needed:
                try:
                    self._restore_ci_setting_or_raise(project_id, original)
                except GitLabMRError:
                    state = _safe_str(after.get("state")) if after else "unknown"
                    raise GitLabMRError(
                        "CRITICAL: original project CI setting could not "
                        "be restored and verified; check GitLab settings "
                        f"immediately (MR state={state})"
                    ) from None

        result = self._merge_result(iid, after)
        result["ci_setting_restored"] = relax_needed
        result["cancel_pending_pipeline_id"] = cancel_pending_pipeline_id
        return result

    # -- merge_skip_ci helpers ------------------------------------------

    def _verified_project_id(self, mr):
        """The merge request's own project id, required to be present and
        an integer. The structural binding checks (iid, project ids equal,
        references.full) already ran in ``_check_merge_preconditions``;
        this reads the same field the project settings GET is verified
        against, so the setting relaxation targets exactly the merge
        request's project."""
        pid = mr.get("project_id")

        if isinstance(pid, bool) or not isinstance(pid, int):
            raise GitLabMRBlocked(
                "the merge request's project_id is missing; the project "
                "binding cannot be verified for the CI exception"
            )

        return pid

    def _require_ci_setting(self, project_id):
        """GET the project and require a boolean
        ``only_allow_merge_if_pipeline_succeeds`` that describes THIS
        project id.

        A missing or non-boolean field is refused rather than guessed at:
        the CI exception must not act on a setting it cannot read.
        """
        payload = self._get_json(self._project_url())

        if payload.get("id") != project_id:
            raise GitLabMRBlocked(
                "the project settings response does not describe the "
                "merge request's project"
            )

        setting = payload.get("only_allow_merge_if_pipeline_succeeds")

        if not isinstance(setting, bool):
            raise GitLabMRBlocked(
                "the project's only_allow_merge_if_pipeline_succeeds "
                "setting could not be read as a boolean; the CI "
                "exception was not attempted"
            )

        return setting

    def _set_ci_setting(self, project_id, value):
        """PUT exactly this one project setting -- nothing else in the
        body -- and map a non-2xx reply to the usual sanitized error."""
        body = json.dumps(
            {"only_allow_merge_if_pipeline_succeeds": value}
        ).encode("utf-8")

        reply = self._transport.request(
            "PUT", self._project_url(), headers=self._headers(json_body=True),
            body=body, timeout=REQUEST_TIMEOUT_SECONDS,
        )

        if not 200 <= reply.status < 300:
            raise _http_error(reply.status)

    def _restore_ci_setting_or_raise(self, project_id, original):
        """PUT the setting back to its original value and verify via GET.

        Raises on any failure -- including an ambiguous network error --
        because a setting whose restoration cannot be verified must be
        surfaced, not assumed.
        """
        try:
            self._set_ci_setting(project_id, original)
            verified = self._require_ci_setting(project_id)
        except GitLabMRError:
            raise GitLabMRError(
                "restoration of the project's "
                "only_allow_merge_if_pipeline_succeeds setting could "
                "not be completed or verified"
            ) from None

        if verified is not original:
            raise GitLabMRError(
                "restoration of the project's "
                "only_allow_merge_if_pipeline_succeeds setting could "
                "not be verified via the project GET"
            )

    def _is_ci_only_blocked(self, mr):
        """True when the merge request's only blocker is the pipeline
        requirement: GitLab reports a CI-only status AND the head SHA is
        exact AND -- when a pipeline exists -- it belongs to that same
        SHA. A stale pipeline SHA is never a CI-only blocker; it is a
        stale read, and ``_check_merge_preconditions`` refuses it before
        this is even consulted."""
        if _safe_str(mr.get("detailed_merge_status")) \
                not in _CI_ONLY_BLOCKED_STATUSES:
            return False

        head = _safe_sha(mr.get("sha"))
        pipeline = _pipeline_of(mr)

        if pipeline is not None and _safe_sha(pipeline.get("sha")) != head:
            return False

        return head is not None

    def _wait_for_mergeable(self, iid, expected,
                            attempts=MERGEABLE_POLL_ATTEMPTS,
                            delay=MERGEABLE_POLL_INTERVAL_SECONDS,
                            allow_ci_only=False):
        """Re-read the merge request until its ``detailed_merge_status``
        says mergeable, bounded and short.

        This waits only for GitLab's asynchronous status recomputation
        after the setting changed. Every re-read re-runs the full
        precondition set with the CI-only widening: a status that stays
        blocked on anything other than CI -- or a stale SHA, or a binding
        problem -- refuses here, and the widening never overrides a
        status it was not given.
        """
        import time

        last = None

        for attempt in range(attempts):
            mr = self._get_mr(iid)
            self._check_merge_preconditions(
                mr, iid, expected, allow_ci_only_blocker=True)
            detailed = _safe_str(mr.get("detailed_merge_status"))

            if detailed in _MERGEABLE_STATUSES:
                return mr

            last = detailed

            if attempt + 1 < attempts:
                time.sleep(delay)

        if allow_ci_only and self._is_ci_only_blocked(mr):
            return mr

        raise GitLabMRBlocked(
            f"the merge request did not become mergeable after the CI "
            f"setting was relaxed "
            f"(detailed_merge_status={last or 'unknown'})"
        )

    def _execute_merge(self, iid, expected):
        url = f"{self._mr_base_url()}{iid}/merge"
        body = json.dumps({"sha": expected, "auto_merge": False}).encode("utf-8")
        reply = self._transport.request(
            "PUT", url, headers=self._headers(json_body=True), body=body,
            timeout=REQUEST_TIMEOUT_SECONDS,
        )

        if not 200 <= reply.status < 300:
            raise _http_error(reply.status)

    # -- checks -----------------------------------------------------------

    def _check_merge_preconditions(self, mr, iid, expected,
                                   allow_ci_only_blocker=False):
        """The merge preconditions, gathered into one refusal.

        ``allow_ci_only_blocker`` is the operator-only CI exception's
        single widening: the pipeline requirement no longer blocks on its
        own, provided the head SHA is exact and the pipeline -- when one
        exists -- belongs to that same SHA. A stale pipeline SHA, any
        other non-mergeable status, binding, branch shape, draft and
        open state all refuse exactly as before. The ordinary ``merge()``
        never passes the flag.
        """
        issues = []
        state = _safe_str(mr.get("state"))

        if state not in _OPEN_STATES:
            issues.append(f"merge request is not open (state={state})")

        title = _safe_str(mr.get("title")) or ""

        if mr.get("draft") or title[:6].lower() == "draft:" \
                or title[:4].lower() == "wip:":
            issues.append("merge request is a draft")

        source = _safe_str(mr.get("source_branch")) or ""

        if not source.startswith(_SOURCE_BRANCH_PREFIXES):
            issues.append(
                "source branch is not a feature/fix/feat branch "
                f"(source={source or 'unknown'})"
            )

        target = _safe_str(mr.get("target_branch"))

        if target != _TARGET_BRANCH:
            issues.append(
                f"target branch is not {_TARGET_BRANCH} "
                f"(target={target or 'unknown'})"
            )

        issues.extend(self._check_project_binding(mr, iid))

        head = _safe_sha(mr.get("sha"))

        if head != expected:
            issues.append(
                "head SHA does not match the expected SHA "
                f"(expected={expected}, actual={head or 'unknown'})"
            )

        issues.extend(self._check_pipeline(mr, expected,
                                           allow_ci_only_blocker))
        issues.extend(self._check_mergeable(mr, allow_ci_only_blocker))

        if issues:
            raise GitLabMRBlocked(
                "merge blocked; no mutation was made: " + "; ".join(issues)
            )

    def _check_project_binding(self, mr, iid):
        """The merge request must belong to the configured project and
        must not come from a different source (fork) project.

        The binding is verified against what the API actually says: the
        iid must match the one requested, the three project ids must be
        present and equal (GitLab reports a project id even for a
        same-project merge request, so a missing id is an unverifiable
        binding, not a same-project one), and -- when the API supplies
        `references.full` -- it must name the configured project path
        and the requested iid, which pins the endpoint's configured
        project to the merge request itself."""
        issues = []
        reported_iid = mr.get("iid")

        if isinstance(reported_iid, bool) or reported_iid != iid:
            issues.append(
                "the merge request's iid does not match the requested iid"
            )

        pid = mr.get("project_id")
        target_pid = mr.get("target_project_id")
        source_pid = mr.get("source_project_id")

        for name, value in (("project_id", pid),
                            ("target_project_id", target_pid),
                            ("source_project_id", source_pid)):
            if isinstance(value, bool) or not isinstance(value, int):
                issues.append(
                    f"the merge request's {name} is missing; its project "
                    "binding cannot be verified"
                )

        if (all(isinstance(value, int) and not isinstance(value, bool)
                for value in (pid, target_pid, source_pid))
                and not (pid == target_pid == source_pid)):
            if source_pid != pid:
                issues.append(
                    "merge request source comes from a different project"
                )
            else:
                issues.append(
                    "merge request does not belong to the configured "
                    "project"
                )

        references = mr.get("references")

        if isinstance(references, dict):
            full = references.get("full")

            if isinstance(full, str) and full != f"{self._project}!{iid}":
                issues.append(
                    "merge request reference does not match the configured "
                    "project"
                )

        return issues

    def _check_pipeline(self, mr, expected, allow_ci_only_blocker=False):
        pipeline = _pipeline_of(mr)

        if pipeline is None:
            if allow_ci_only_blocker:
                # With the CI requirement waived there is nothing to
                # check: the head SHA is exact (verified above) and no
                # pipeline exists to belong to another commit.
                return []

            return ["no pipeline has run for this merge request"]

        pipeline_sha = _safe_sha(pipeline.get("sha"))

        if pipeline_sha != expected:
            return [
                "the pipeline does not belong to the expected head SHA "
                f"(pipeline sha={pipeline_sha or 'unknown'})"
            ]

        status = _safe_str(pipeline.get("status"))

        if status != "success":
            if allow_ci_only_blocker:
                # The exception waives the success requirement only; the
                # exact-SHA check above is never waived.
                return []

            return [
                f"the pipeline for this SHA is not successful "
                f"(pipeline status={status or 'unknown'}); re-check status "
                "once it finishes"
            ]

        return []

    def _check_mergeable(self, mr, allow_ci_only_blocker=False):
        detailed = _safe_str(mr.get("detailed_merge_status"))

        if detailed in _MERGEABLE_STATUSES:
            return []

        if allow_ci_only_blocker and detailed in _CI_ONLY_BLOCKED_STATUSES:
            return []

        return [
            f"merge request is not mergeable "
            f"(detailed_merge_status={detailed or 'unknown'}); "
            "approvals, conflicts and branch protection must resolve "
            "on the GitLab side"
        ]

    # -- sanitized views ----------------------------------------------------

    def _mr_view(self, mr):
        pipeline = _pipeline_of(mr)

        return {
            "iid": mr.get("iid"),
            "state": _safe_str(mr.get("state")),
            "source_branch": _safe_str(mr.get("source_branch")),
            "target_branch": _safe_str(mr.get("target_branch")),
            "sha": _safe_sha(mr.get("sha")),
            "detailed_merge_status": _safe_str(mr.get("detailed_merge_status")),
            "pipeline_status": (
                _safe_str(pipeline.get("status")) if pipeline else None
            ),
            "pipeline_sha": (
                _safe_sha(pipeline.get("sha")) if pipeline else None
            ),
            "web_url": _safe_web_url(mr.get("web_url"), self._base),
            "merged_commit_sha": _merged_commit_sha(mr),
        }

    def _merge_result(self, iid, after):
        state = _safe_str(after.get("state"))
        merged = state == "merged"
        pending = not merged and state in _OPEN_STATES
        result = {
            "iid": iid,
            "accepted": True,
            "merged": merged,
            "pending": pending,
            "state": state,
            "detailed_merge_status": _safe_str(
                after.get("detailed_merge_status")
            ),
            "merged_commit_sha": (
                _merged_commit_sha(after) if merged else None
            ),
            "web_url": _safe_web_url(after.get("web_url"), self._base),
        }

        if merged:
            result["message"] = "merge request merged"
        elif pending:
            result["message"] = (
                "the merge request is accepted but not merged yet; "
                "re-check status"
            )
        else:
            result["message"] = (
                f"the merge request is no longer open (state={state})"
            )

        return result


def configure_from_env(env=None):
    """Convenience for the registry wiring: build a client from env."""
    return GitLabMRClient.from_env(env=env)
