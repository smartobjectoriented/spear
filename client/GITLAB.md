# GitLab tools — operator setup

SPEARKA reaches GitLab through controller-side adapters
(`src/client/harness/gitlab_api.cpp` for the API, `gitlab_mr.cpp` for the
guarded merge). The host, the API base and the token are operator
configuration: the model names an API path, never a URL, a host or a token,
and no output, error or audit record ever carries the token.

The token's own scope and role are the boundary: every REST path under
`/api/v4`, every method and the GraphQL endpoint are reachable, for the
configured project and for any other project or group the token can see.

## Environment

The controller (spearka-chat, and the bridge/worker of `spearka-connect`)
inherits its environment:

| Variable | Meaning |
|---|---|
| `SPEARKA_GITLAB_TOKEN_FILE` | Path to a file whose content is the token. Setting it, or `SPEARKA_GITLAB_TOKEN`, enables the GitLab tools. |
| `SPEARKA_GITLAB_TOKEN` | The token itself. Prefer the file. |
| `SPEARKA_GITLAB_PROJECT` | The default project, e.g. `mecatronyx/opencnc/opencn-ng`: what `:id` and a project-relative path name, the project of the reports, and the one project the merge tool may touch. Optional for `gitlab_api`, required for the merge tool and the reports. |
| `SPEARKA_GITLAB_GROUP` | What `:group` names. Defaults to the top-level namespace of `SPEARKA_GITLAB_PROJECT` (`mecatronyx`). |
| `SPEARKA_GITLAB_BASE_URL` | Optional. Strict HTTPS with an API path (e.g. `https://gitlab.example.com/api/v4`); defaults to `https://gitlab.com/api/v4`. GraphQL goes to its sibling, `.../api/graphql`. Plain HTTP, or a URL with a query, fragment or userinfo, is refused. |

A project's `spearka-private/local.conf` may set `SPEARKA_GITLAB_PROJECT` and
`SPEARKA_GITLAB_GROUP`; keep the token in your own configuration, never in a
project's tree.

### In the container

The `spearka` launcher passes `SPEARKA_GITLAB_PROJECT`, `SPEARKA_GITLAB_GROUP` and
`SPEARKA_GITLAB_BASE_URL` from either `local.conf` into the container, and
`SPEARKA_GITLAB_TOKEN` by name only (its value never appears in docker's
command line). The simplest setup:

```
install -m 600 /dev/stdin "$SPEARKA_STATE_DIR/connect/gitlab.token" <<< "<token>"
```

and, in `~/.config/spearka/local.conf`:

```
SPEARKA_GITLAB_TOKEN_FILE="$SPEARKA_STATE_DIR/connect/gitlab.token"
SPEARKA_GITLAB_PROJECT=mecatronyx/opencnc/opencn-ng
```

A token file under the state directory is read at `/state/...` in the
container; `$SPEARKA_STATE_DIR/connect/gitlab.token` is picked up even when
`SPEARKA_GITLAB_TOKEN_FILE` is not set. A file elsewhere is bound read-only at
`/run/spearka-gitlab.token`.

## Token

A personal, group or project access token. `read_api` is enough to read;
`api` is needed to write. The role decides the rest: creating issues needs
Reporter, branches Developer, Pages settings and CI variables Maintainer.
A project or group access token cannot reach what it was not granted.

Store it in a private file **outside every writable corpus root**,
ideally `$SPEARKA_STATE_DIR/connect/gitlab.token` (chmod 600). That location
is a declared SPEARKA credential path: reads of it are refused, to the file
tools and to the commands that name it. Any other location you configure
via `SPEARKA_GITLAB_TOKEN_FILE` is protected the same way — the configured
path, and the path it resolves to, are credential paths too.

Never paste the token into a chat message, a commit, a shell command or a
tool argument. If it leaks, revoke it in GitLab and issue a new one.

## Model tools

Exposed to the main role in non-coding turns when a token is configured
and the session is not offline (`--no-network`):

* `gitlab_api(method, path, body, max_pages)` — one REST call. `path` is
  relative to `/api/v4`: `projects/:id/pipelines?ref=main`. `:id` is the
  URL-encoded `SPEARKA_GITLAB_PROJECT`, `:group` the group; a path whose first
  segment is no top-level resource (`pipelines?ref=main`) is taken relative
  to the project, and another project is named by its URL-encoded path
  (`projects/group%2Fproject/issues`). A host, `..`, userinfo, a fragment,
  whitespace or a backslash in the path is refused. Lists follow GitLab's
  pages up to `max_pages` (at most 10); the result names the next page.
  Output is compact JSON cut at 24 KiB with a marker.
* `gitlab_graphql(query, variables)` — one GraphQL document, for what REST
  lacks (work items, the new epics).
* `gitlab_pipeline_status(ref)` — the latest pipeline of a ref (the default
  branch when omitted) and every job's stage, status, id and duration.
* `gitlab_job_log(job_id, tail_bytes)` — the end of a job's log, cleaned of
  terminal sequences.
* `gitlab_pages_status()` — the Pages access level, the site and its
  deployments, the latest pages job. Use it rather than fetching a Pages
  site that needs a login.
* `gitlab_mr_status(iid)` and `gitlab_mr_merge(iid, expected_sha)` — the
  guarded merge below.

The coding core does not dispatch these tools — it executes only its own
coding handlers (`src/client/agent/dispatch.cpp`) — so reach GitLab from the
non-coding main turns or from `!gitlab`.

## Reads, writes and approval

* A GET, a GraphQL query and the reports read under the session's web
  policy, in every mode.
* A POST, PUT, PATCH or DELETE, and a GraphQL document holding a
  `mutation`, is a write to a remote: granted without a question in
  `--auto` (as `remote:write` is), asked of the operator **once per call**
  in `--ask` and in `--safe`. A turn that only reads (a reviewer or explorer
  role, or a request that forbids changes) cannot write.
* `--no-network` refuses every GitLab tool.
* Every call, read or write, is written to the audit trail: method, path
  without its query, HTTP status and byte counts, and whether the operator
  approved — never the token or a body.

## git over HTTPS

When a token is configured, every command SPEARKA runs gives git a credential
helper for the GitLab host of `SPEARKA_GITLAB_BASE_URL` (gitlab.com by
default), so `git clone`, `fetch` and `push` of `https://<host>/...`
authenticate as `oauth2` with the token. The helper reads the token when git
asks for it, from `SPEARKA_GITLAB_TOKEN` or the token file: it is in no argv,
configuration value or log. Pushing needs the `write_repository` scope (or
`api`). The push itself is a git command like any other: every form runs,
asked in `--ask` and `--safe`, granted in `--auto`
(`doc/source/harness/security_model.rst`).

## Commands

Operator commands, always available regardless of turn restrictions on
model tools, through the same handlers and gates:

```
!gitlab pages
!gitlab pipeline [ref]
!gitlab log <job-id> [tail-bytes]
!gitlab GET|POST|PUT|PATCH|DELETE <path> [json body]
!gitlab graphql <document>
!gitlab status <iid>
!gitlab checks <iid>
!gitlab merge <iid> <full-40-hex-sha> [--skip-ci [--cancel-pending-ci=ID]]
```

Examples:

```
!gitlab GET projects/:id/pipelines?ref=main&per_page=5
!gitlab POST projects/:id/issues {"title": "Pages are stale", "labels": "ci"}
!gitlab POST projects/:id/repository/branches {"branch": "fix/pages", "ref": "main"}
!gitlab POST groups/:group/epics {"title": "Release 2"}
```

Typing a write is a request, not an approval: `--ask` and `--safe` still
ask.

## Merge requests

`gitlab_mr_merge` is stricter than a `gitlab_api` PUT on
`merge_requests/:iid/merge`, and both remain: the merge tool needs
`SPEARKA_GITLAB_PROJECT`, the dedicated `gitlab:merge` capability, and
re-reads the merge request first.

### What merge enforces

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


#### Explicit operator CI exception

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
