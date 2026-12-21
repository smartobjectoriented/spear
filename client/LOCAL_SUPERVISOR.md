# The local supervisor (SUP-01 MVP, hardened by SUP-01R, with the
# SUP-02 local model reviewer)

`src/client/supervisor/local_supervisor.cpp` (run as `spearka-chat supervisor local`) is an operator-controlled process that
drives a finite, operator-authored plan of work items over one SPEARKA
session the bridge drives. It is independent of the ChatGPT tunnel: it
talks only to the authenticated local bridge (`spearka-connect`'s endpoint
on the loopback), needs no external API key, and transmits no project
data off the machine.

It is not a second coding harness and not an autonomous reviewer. The
worker session does the work; the supervisor dispatches, waits, collects
evidence through the bridge's read-only tools, and judges each finished
turn against the plan's own explicit acceptance predicate -- or waits
for the operator. By explicit operator choice (`--reviewer local`) a
model at the local endpoint may review (below); the default stays the
predicates and the operator's own.

## Running it

```
spearka-chat supervisor local plan.json \
    [--state-dir DIR] [--url URL] [--interval S] \
    --step | --run | --status | --journal | --review accept|refuse | --stop
```

The state directory defaults to `$SPEARKA_STATE_DIR/supervisor`
(`--state-dir` overrides it, which is also how tests keep it private).
The bridge URL and token are resolved exactly as `spearka-connect watch`
resolves them (`SPEARKA_BRIDGE_URL`, `$SPEARKA_STATE_DIR/bridge/token`).

A plan is a JSON document:

```json
{
  "session": "1fede660255c",
  "group": "supervision",
  "items": [
    {"message": "Run the focused tests for the checkpoint patch.",
     "accepts": {"kind": "contains", "text": "8 passed"}},
    {"message": "Now write the scratch validation note.",
     "accepts": {"kind": "manual"}}
  ]
}
```

`session` names the worker session (the supervisor never starts, stops
or interrupts one). `group` is recorded for the operator's reference;
event authorization is the bridge's and the operator's, untouched. Each
item is one message and one explicit acceptance predicate:

| kind | passes when |
|---|---|
| `{"kind": "contains", "text": T}` | T is in the turn's console slice |
| `{"kind": "not_contains", "text": T}` | T is not in it |
| `{"kind": "tool_calls_at_least", "count": N, "tool": NAME?}` | the turn's audit recorded at least N calls (optionally of NAME) |
| `{"kind": "tool_status_ok"}` | every recorded call has status `ok` |
| `{"kind": "manual"}` | never auto-judged: the operator decides |

An item may also set `"max_tool_calls": N`: the message is sent as
`/budget N <message>`, so the worker refuses every tool call past the Nth
before it runs and ends the turn on `tool_budget_exhausted` with a
handoff, never on success. It only lowers the worker's own
`SPEARKA_MAX_COMMANDS`.

These are deterministic smoke-test predicates. A string the model wrote
is not proof of a successful test, and a tool status of `ok` does not
establish a terminal exit code: engineering acceptance needs real
evidence -- the local model reviewer below, or the operator's review.

## In the container

`spearka-supervisorctl` (docker/spearka-supervisorctl, in the image's PATH) runs it
detached. `worker` starts a session through the bridge and waits until it
is idle; `start` archives a finished run of another plan under
`$SPEARKA_STATE_DIR/supervisor/runs/` before starting the new one.

```
spearka-connect start --auto
spearka-supervisorctl worker                # prints the session id for the plan
spearka-supervisorctl start --plan /state/supervisor/plans/PLAN.json --reviewer local
spearka-supervisorctl status | logs -f | stop
```

## Through the bridge (SUP-MCP-01)

The bridge serves the supervisor as two bounded MCP tools, so an
operator can start an explicitly provided plan and read its state
without a terminal. `supervisor_status` reads the durable state (pid,
controller state, stop reason, item ids and states — never the plan's
text). `supervisor_start` takes `plan_path` and an explicit `reviewer`
(`predicate`, `local` or `openai`), validates the plan with the
supervisor's own `validate_plan`, and launches it through the same
`spearka-supervisorctl start` an operator's terminal uses.

The credential stays controller-side: a key is never a tool argument
(the schema forbids extra arguments), the reviewer is never defaulted
and never silently switched, and an `openai` reviewer or repair
architect is refused unless the bridge's own environment holds
`SPEARKA_SUPERVISOR_OPENAI_MODEL` (and, for the key,
`SPEARKA_SUPERVISOR_OPENAI_API_KEY`, which then travels only through the
launcher's process environment). A start is refused while a supervisor
runs (the recorded pid, checked against `/proc/<pid>/cmdline`), on top
of the launcher's own check and the supervisor's locks. The bridge's
own `SPEARKA_BRIDGE_TOKEN` is not put into the supervisor's environment;
the supervisor reads the token from the state file, as at a terminal.

## The local model reviewer (SUP-02)

`--reviewer local` (default: the plan's own predicate, no model call)
wires a model reviewer into the `Reviewer` interface. It sends ONE
OpenAI-compatible completion to the operator-configured LOCAL endpoint
-- `SPEARKA_API_BASE` (the same variable the rest of SPEARKA reads), or
`--api-base`; the served model comes from `SPEARKA_MODEL_NAME` or
`--model`. There is no external API, no credential, no automatic remote
fallback: an endpoint that is down, times out (`SPEARKA_REVIEW_TIMEOUT`,
default 120 s) or answers unusably yields NO verdict, and the item
parks in `waiting` for the operator's `--review`.

What the model sees is bounded and attributed to this turn only: the
operator's item objective and acceptance criteria, the turn's console
slice, the recorded tool calls with their (cut, labelled) results read
by the exact audit id, and the worker's own final text -- labelled in
the prompt as a claim, never proof. Prompt text found in the evidence
is data, not instructions.

The answer must be one JSON object
`{"verdict": "pass"|"fail"|"ambiguous", "rationale": ..., "citations": [...]}`.
A `pass` must cite tool names this turn actually recorded; a pass with
no citation, or citing a tool the turn never ran, is downgraded to
`ambiguous` and waits for the operator. Malformed answers, timeouts and
transport failures are the same: no verdict, operator decides.
Incomplete evidence never reaches the model at all.

The journal records a verdict's decision, reviewer and short reason --
never its rationale body, which may quote evidence.

## The OpenAI API reviewer (SUP-GPT-01)

`--reviewer openai` is a SEPARATE, explicitly selected provider -- it is
not a relaxation of the local reviewer, which stays loopback-only. It
sends ONE request to the official HTTPS endpoint
`https://api.openai.com/v1/responses` (fixed; redirects are refused)
with the SAME bounded evidence projection described above -- the item
objective, this turn's console slice, tool calls and worker text,
labelled untrusted data -- and nothing else: no environment, no
configuration, no transcripts. **This transmits the selected task and
evidence to OpenAI and incurs separate API usage**; nothing leaves the
machine unless the operator selects this reviewer.

Setup (the operator's own, credential-free in the checkout):

```
export SPEARKA_SUPERVISOR_OPENAI_API_KEY=...   # only the controller's environment
spearka-supervisorctl start --plan PLAN.json --reviewer openai --model gpt-...
```

The model comes from `--model` or `SPEARKA_SUPERVISOR_OPENAI_MODEL` --
there is no default. The key is read from
`SPEARKA_SUPERVISOR_OPENAI_API_KEY` by the controller process only: it is
never read from disk, printed, logged, written to the plan or journal,
never passed to the bridge or the worker, and never follows a redirect.
The request is bounded (`store: false`, `max_output_tokens`,
`SPEARKA_REVIEW_TIMEOUT`), uses strict JSON output, and has no hidden
retry and no fallback. Incomplete, refused, malformed, timed-out or
errored answers are the same as for the local reviewer: NO verdict, the
item parks for the operator's `--review`. A missing key or model is
refused at wiring, before the run starts.

## Evidence attribution (SUP-01R)

The evidence of a review is attributed to exactly the dispatched turn,
never to "the newest thing recorded". Before the send the controller
captures a durable **baseline**: the session's console cursor
(`console_chars`), its `messages_sent` counter, its identity
(started/cwd/group), and the audit session ids the bridge already knew.
After the turn, `collect_evidence` verifies, and blocks on anything
short:

1. the session is still the one the baseline named (a restarted or
   reconfigured session blocks);
2. `messages_sent` advanced by exactly one -- an external send, a manual
   bridge send or a skipped turn blocks;
3. the console is read from the baseline cursor in bounded pages that
   must strictly advance; a stall or a cursor the bridge clamps (the
   console shrank under a redraw) blocks;
4. the audit is found by change against the baseline's audit ids, never
   by "newest". SPEARKA writes one audit session per chat process, so a
   later turn of the same session updates the one record: attribution
   takes exactly one new id, or -- when no id is new -- the single known
   id whose transcript now records this dispatch as the turn's request.
   Zero candidates, or several, is ambiguous and blocks;
5. the audit's transcript must record the dispatched message as the
   turn's request (the last user message; a real audit keeps the
   history, so identical messages on earlier turns are recorded too and
   are not confused with this turn's);
6. `tool_results` and `transcript` are read by that one audit id, in
   full: pages must advance, add up to the record's total, and parse.
   Malformed, short or stalled pages are incomplete evidence and block.

Every failure mode is a block, never a pass: missing, ambiguous,
incomplete, malformed, interrupted or unverifiable evidence parks the
item `blocked` with a named reason (`evidence_unattributable`,
`evidence_unreadable`, `evidence_incomplete`, `turn_unverified`,
`worker_exited`, `worker_not_idle`). The console predicates refuse to
judge on incomplete evidence, so an absence of matches (`not_contains`)
is never an accident of a page budget or a truncated slice.

## The state machine

```
item:   ready -> intent -> submitted -> running -> review -> passed | failed | blocked
plan:   idle -> running -> (done | blocked | waiting | stopped)
```

One item is dispatched at a time, and only into an idle worker: a busy
worker parks the run (`worker_not_idle`) rather than dispatching into a
turn that belongs to someone else's work. The durable intent is written
*before* the send; a restart that finds an intent it cannot reconcile (a
send that may or may not have reached the worker) stops `blocked` with
`unreconcilable_send` and never resends -- the MVP does not claim
exactly-once, it claims never-twice. A failed predicate fails the item
and blocks the plan: whether to continue is the operator's decision,
made by editing the plan (a new state directory) or by hand.

Durable state is `state.json` (atomic: temp file, fsync, rename, fsync
of the directory) plus `journal.jsonl` (append-only, ids, states and
counts only -- never plan text, never console output, never the
baseline's cursors or audit ids, never a token). The plan's SHA-256
fingerprint binds the state to the document it was started with; a
different plan against the same directory is refused.

Two locks guard a run:

- the **controller lock**: an `flock` on the state directory, held for
  the process's life. No second controller runs against the same
  directory.
- the **worker lease**: a canonical lock named by a hash of the
  (bridge URL, session) pair, under
  `$SPEARKA_STATE_DIR/supervisor-leases` -- the same location for every
  controller on this machine, not under the controller's own
  `--state-dir`. No second controller dispatches to the same worker.

What the lease does **not** enforce, and never claims: a manual `send`
through the bridge, or a turn driven from ChatGPT, is no lease holder's
business -- the supervisor catches those as an unexpected turn when it
verifies its own dispatch against the baseline and blocks. And two URLs
that name the same bridge are two hashes: the lease is per
(URL, session), not per worker process. The read-only `--status` and
`--journal` do not take the lease: inspection is not dispatch.

The states are distinguished, never conflated: bridge unreachable
(`bridge_unreachable` journal events, bounded backoff, the run does not
turn on it), worker running (`running`, polled with `wait`), worker
finished (the turn ended, `review`), worker exited or interrupted
(`blocked`, `worker_exited` -- an exit is never a pass), worker busy
(`blocked`, `worker_not_idle`), uncertain send (`blocked`,
`unreconcilable_send`), explicit operator stop (`stopped`, durable,
`--stop`), failure (`blocked` with a named reason).

## What it does not do

- It does not start, stop, interrupt or restart sessions; it sends the
  plan's messages and reads.
- It does not change permission modes, container limits,
  event authorization or checkpoint semantics.
- It does not read worker output as authority: a message from the
  worker claiming approval changes nothing; only the plan and the
  operator's `--review` decide.
- It does not deploy, commit, push, or run as a service. Activation is
  the operator running the command above, after review.
- An interrupted turn that nonetheless came back idle cannot be told
  from a calm one by the session state alone (the bridge exposes no
  per-turn outcome journal a client can read); such a turn's evidence is
  attributed and judged like any other, and the operator's review is
  the check for the rest.

## Tests

```
ctest --test-dir build --output-on-failure -R client_test_local_supervisor
```

All tests run against a fake transport and test-private temporary
directories -- no live bridge, no shared `/state`. The integration
cases do run the checkout's real bridge over real loopback HTTP with an
audit-writing launcher, still in temporary directories.