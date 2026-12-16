# GitLab merge request tools — operator setup

SPEAR can read the status of, and merge, merge requests of **one**
configured GitLab project through a controller-side adapter
(`src/client/harness/gitlab_mr.cpp`). Everything the adapter uses — endpoint, project,
token — is operator configuration. The model never supplies a URL, a
project, a token or a mode, and no output, error or audit record ever
carries the token.

## Environment

The bridge/worker process inherits its environment, so set these where
`spear-connect` (bridge and worker) is launched:

| Variable | Meaning |
|---|---|
| `SPEAR_GITLAB_PROJECT` | The one project this session may touch, e.g. `mecatronyx/opencnc/opencn-ng`. Set it to enable the merge tool; without it the status command reports missing configuration. |
| `SPEAR_GITLAB_TOKEN` | The token itself. Prefer `SPEAR_GITLAB_TOKEN_FILE`. |
| `SPEAR_GITLAB_TOKEN_FILE` | Path to a file whose content is the token. |
| `SPEAR_GITLAB_BASE_URL` | Optional. Must be strict HTTPS with an API path (e.g. `https://gitlab.example.com/api/v4`). Defaults to the fixed `https://gitlab.com/api/v4`. Plain HTTP, or a URL with a query, fragment or userinfo, is rejected at startup of any GitLab call. |

Do **not** pass the token through a shell environment that ends up in a
command's argv or a subprocess environment; the adapter reads the
environment directly and sends the token only as the `PRIVATE-TOKEN`
request header.

## Token

Use a **project access token** with the `api` scope and the minimum role
that is allowed to merge to `main` in the project (typically Developer if
branch protection allows developers to merge; otherwise whatever role
satisfies the project's own rules). A project access token cannot reach
projects it was not granted.

Store it in a private file **outside every writable corpus root** the
session can read or write, ideally:

```
$SPEAR_STATE_DIR/connect/gitlab.token   (chmod 600)
```

and point `SPEAR_GITLAB_TOKEN_FILE` at it. That location is a declared
SPEAR credential path: reads of it are refused, and a directory bound
into a sandbox has it masked. Any other location you configure via
`SPEAR_GITLAB_TOKEN_FILE` is protected the same way — the configured
path, and the path it resolves to, are credential paths too — but keep it
outside the corpus and private to the SPEAR user regardless.

Never paste the token into a chat message, a commit, a shell command or a
tool argument. If it leaks, revoke it in GitLab and issue a new one.

## Commands

Operator commands, always available regardless of turn restrictions on
model tools:

```
!gitlab status <iid>
!gitlab merge <iid> <full-40-hex-sha>
```

Examples:

```
!gitlab status 27
!gitlab merge 27 <full SHA returned by status>
```

Both go through the same handlers, policy and gates as the model's tools
(`gitlab_mr_status`, `gitlab_mr_merge`); `!gitlab` is not a bypass. In
`ask` mode the merge still prompts for confirmation exactly as a
model-driven call does — typing the command is a request, not an approval.

## Model tools and where they are available

* `gitlab_mr_status(iid)` — read-only. `gitlab_mr_merge(iid,
  expected_sha)` — mutating. Both are exposed to the **main role in
  non-coding turns** when the session is not offline (`--no-network`).
  Merge additionally requires `SPEAR_GITLAB_PROJECT` and ask/auto mode.
  Status without configuration reports the missing setting.
* The **coding core does not dispatch these tools** — it executes only
  its own six coding handlers (`src/client/agent/dispatch.cpp`) — and the coding
  toolset withholds them by design. That is a documented boundary, not a
  missing feature: reach GitLab from the non-coding main turns or from
  `!gitlab`.
* Read-only, planning, explorer and reviewer turns never see the merge
  tool; a read-only or gate-held turn cannot merge even if the session
  mode would allow it.

## What merge enforces

The adapter re-reads the merge request and merges only when **all** of
the following hold; otherwise nothing is mutated and the refusal says
what failed:

* the merge request is open and not a draft (`draft` flag, or a `Draft:`
  / `Wip:` title);
* the source branch is a `feature/`, `fix/` or `feat/` branch of the
  configured project (a different source project is refused);
* the target branch is `main`;
* the merge request belongs to the configured project — iid, project ids
  and `references.full` are all verified, and a missing project id is an
  unverifiable binding, not a same-project one;
* the head SHA equals the `expected_sha` you passed (a stale SHA is
  refused — re-read status);
* a pipeline ran for exactly that SHA and its status is `success`;
* GitLab's own `detailed_merge_status` says the request is mergeable.

Approvals, required pipelines, conflicts and branch protection are left
for the GitLab server to enforce; the adapter never asks for a bypass.
After the API accepts the merge it re-reads the merge request and reports
what it actually is: **accepted-but-pending is reported as pending, never
as a merge**.

Mode policy: `--no-network` denies both tools; safe allows status under
the existing read-only web policy but denies merge; ask merges only
after an explicit confirmation; auto merges through the dedicated
`gitlab:merge` capability — generic remote-write authorization is never a
merge grant. Every authorized attempt, successful or blocked, is written
to the mutation audit trail with sanitized text only.


### Explicit operator CI exception

For an explicitly authorized exception, the operator (not the model tool)
can use `!gitlab merge IID FULL_SHA --skip-ci`. It preserves the ordinary
authorization, project/branch binding, head SHA and GitLab mergeability
checks. If required, it temporarily changes the project's
`only_allow_merge_if_pipeline_succeeds` setting and verifies restoration
in a finally block. This is a project-wide setting, not a per-MR switch;
avoid concurrent merges during the short exception window. If restoration
cannot be verified (including process or network failure), check the
project settings immediately. The normal merge path still requires a
successful pipeline. No approval or branch protection is waived.
