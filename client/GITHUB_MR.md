# GitHub pull request tools — operator setup

SPEARKA can read the status and CI checks of, and merge, pull requests of
**one** configured GitHub repository through a controller-side adapter
(`src/client/harness/github_mr.cpp`). Everything the adapter uses — endpoint, owner,
repository, token — is operator configuration. The model never supplies a
URL, an owner, a repository, a token or a mode, and no output, error or
audit record ever carries the token.

There is **no CI-exception path** for GitHub: unlike `!gitlab merge
--skip-ci`, there is no way to merge with CI red, pending or unverified.

## Environment

The bridge/worker process inherits its environment, so set these where
`spearka-connect` (bridge and worker) is launched:

| Variable | Meaning |
|---|---|
| `SPEARKA_GITHUB_OWNER` | The one repository owner this session may touch, e.g. `spearka`. Together with `SPEARKA_GITHUB_REPO` it enables the merge tool; without it the status command reports missing configuration. |
| `SPEARKA_GITHUB_REPO` | The one repository name, e.g. `opencn`. |
| `SPEARKA_GITHUB_TOKEN` | The token itself. Prefer `SPEARKA_GITHUB_TOKEN_FILE`. |
| `SPEARKA_GITHUB_TOKEN_FILE` | Path to a file whose content is the token (bounded read; empty or oversized content is refused). |
| `SPEARKA_GITHUB_BASE_URL` | Optional. Must be strict HTTPS with a bare host (no userinfo, query or fragment), e.g. `https://github.example.com/api/v3`. Defaults to the fixed `https://api.github.com`. Plain HTTP or a URL with credentials, query or fragment is rejected before any request. |

Do **not** pass the token through a shell environment that ends up in a
command's argv or a subprocess environment; the adapter reads the
environment directly and sends the token only as the `Authorization:
token …` request header. Every URL the adapter builds comes from the
configured base and repository; a redirect is refused, never followed.

## Token

Use a fine-grained personal access token (or app token) scoped to the one
repository, with the minimum permissions that allow merging to `main`
(typically *Contents: read and write* and *Pull requests: read and write*;
branch protection and required checks on the server stay in force).

Store it in a private file **outside every writable corpus root** the
session can read or write, ideally:

```
$SPEARKA_STATE_DIR/connect/github.token   (chmod 600)
```

and point `SPEARKA_GITHUB_TOKEN_FILE` at it. That location is a declared
SPEARKA credential path: reads of it are refused, to the file tools and to
the commands that name it. Any other location you configure via
`SPEARKA_GITHUB_TOKEN_FILE` is protected the same way — the configured
path, and the path it resolves to, are credential paths too — but keep it
outside the corpus and private to the SPEARKA user regardless.

Never paste the token into a chat message, a commit, a shell command or a
tool argument. If it leaks, revoke it in GitHub and issue a new one.

## Commands

Operator commands, always available regardless of turn restrictions on
model tools:

```
!github status <number>
!github checks <number>
!github merge <number> <full-40-hex-sha>
```

Examples:

```
!github status 42
!github checks 42
!github merge 42 <full SHA returned by status>
```

All go through the same handlers, policy and gates as the model's tools
(`github_mr_status`, `github_mr_merge`); `!github` is not a bypass. In
`ask` mode the merge still prompts for confirmation exactly as a
model-driven call does — typing the command is a request, not an approval.

## Model tools and where they are available

* `github_mr_status(number)` — read-only. `github_mr_merge(number,
  expected_sha)` — mutating. Both are exposed to the **main role in
  non-coding turns** when the session is not offline (`--no-network`).
  Merge additionally requires `SPEARKA_GITHUB_OWNER`, `SPEARKA_GITHUB_REPO`
  and ask/auto mode. Status without configuration reports the missing
  setting.
* Read-only, planning, explorer and reviewer turns never see the merge
  tool; a read-only or gate-held turn cannot merge even if the session
  mode would allow it.

## What merge enforces

The adapter re-reads the pull request and merges only when **all** of the
following hold; otherwise nothing is mutated and the refusal says what
failed:

* the pull request is open, not merged and not a draft;
* head and base both belong to the configured owner/repository (checked
  case-insensitively against `repo.full_name`);
* the head branch is a `feature/`, `fix/` or `feat/` branch;
* the base branch is `main`;
* the head SHA equals the `expected_sha` you passed (a stale SHA is
  refused — re-read status);
* the pull request is explicitly `mergeable` with `mergeable_state`
  `clean`; `unknown`, `blocked`, `unstable`, `draft` and `has_conflicts`
  are refused;
* the CI evidence for exactly that SHA is complete and green: the
  combined status (`/commits/<sha>/status`, `?per_page=100&page=1`) with
  combined state `success` and every context `success` — or, when there
  are no statuses at all, `pending` combined state covered by at least one
  check run (`/commits/<sha>/check-runs?filter=latest&per_page=100&page=1`)
  whose latest runs are all `completed` with conclusion `success` and
  `head_sha` equal to the expected SHA.

The CI reads are **bounded and counted**: a response whose `total_count`
exceeds 100, disagrees with the entries returned, or is missing, is
refused rather than merged on partial evidence. Zero status contexts and
zero check runs is never green. The combined status object's `sha` must
match the expected SHA.

Before the merge call the pull request is re-read and every eligibility
check is repeated; a head that moved during verification is refused. The
expected SHA is sent as GitHub's own precondition (`{"sha": …}` on
`PUT /repos/<owner>/<repo>/pulls/<number>/merge`). The mutation is never
retried. After the API accepts the merge the adapter re-reads the pull
request and reports only a verified result: `merged` true, state `closed`,
head SHA unchanged and `merge_commit_sha` equal to the SHA the merge call
returned. An accepted-but-unverifiable merge is reported as an error with
"do not retry", never as a merge.

Pushing the branch is plain git: every `git push` form runs, asked in
`--ask` and `--safe` and granted in `--auto` as `remote:write`, with the
credentials git has (the forwarded ssh-agent in the container,
`doc/source/start/container_run.rst`).

Mode policy: `--no-network` denies all three operations; safe allows
status and checks under the existing read-only web policy but denies
merge; ask merges only after an explicit confirmation; auto merges through
the dedicated `github:merge` capability — generic remote-write
authorization is never a merge grant. `without_network()` drops
`github:merge` from every mode. Every authorized attempt, successful or
blocked, is written to the mutation audit trail with sanitized text only.