# EXPLORATION-03 — integrated checkpoint

2026-12-11. Decision: retain 03C as an experimental candidate; do not
activate it in the reference harness by default. No additional controller
model call is needed. A net improvement in autonomous exploration is not
established.

## Mechanism

At the existing periodic objective-review or stall boundary, after the
current tool-call batch, request a compact SPEAR_CHECKPOINT JSON line in
the next ordinary model response. Number tool observations E1, E2, etc.
in model-visible messages only. The model uses the same history, without
a second evidence selection or independent inference. The deterministic
validator checks decision shape, unique existing references, bounded
remaining/next strings, and consistency with proposed tool calls or a
final answer. COMPLETE requires at least one successful non-refused
reference, no remaining text, no calls and a nonempty answer. This is
structural validation, not semantic proof of correctness. No automatic
halt, retry, permission change or extra model call. Valid checkpoints
with tool calls stay in model-visible assistant history; control lines
are removed from the final user answer. Canonical ToolRecords are not
modified. Existing guardrails and advisories are retained.

03B removes the arbitrary maximum of six references. 03C allows a late
checkpoint after a tool-only response, without repeating the request.
Missing first responses are recorded; late and unsolicited checkpoints
are distinguished. A recognized control line is stripped from the
final answer after a checkpoint has been requested, including budget
summaries. The experimental callback is disabled in replay; compatibility
of candidate recordings with replay/training is not established.

## Controlled source fixture

Twelve original source files were copied into
experiments/fixtures/EXPLORATION-03. Their SHA-256 values and exact prompt,
oracle and acceptance criteria were written before the first live run.
All four source-analysis sessions used the same fixture cwd, fresh
history, --single-root, tool budget 40, Qwen4-35B-A3B Q8, 1048576 context,
bounded thinking 12288 (recording alias qwen3). The runtime snapshots
were created from the reference or temporary patch; the original runtime
files were restored and hashes checked before each live request.
The source fixture contained no experimental patches or reports.
This addresses the observed source contamination in EXPLORATION-02.
--single-root is used only for the controlled comparison, not a change
to normal permissions. No fixed seed or full server sampling freeze.

## Results

| Metric | Reference | 03 | 03B | 03C |
| --- | ---: | ---: | ---: | ---: |
| Tool calls | 15 | 13 | 16 | 23 |
| Successful calls | 15 | 13 | 16 | 21 |
| Model calls | 11 | 6 | 11 | 10 |
| Additional reviewer calls | 0 | 0 | 0 | 0 |
| Generated tokens | 6529 | 5105 | 4573 | 8058 |
| Sum prompt tokens | 296170 | 148019 | 373136 | 465353 |
| Normal completion | yes | yes | yes | yes |
| Valid requested checkpoint | n/a | 0 | 0 | 1 |
| Valid unsolicited checkpoint | n/a | 0 | 0 | 1 |

03: model produced COMPLETE and seven valid existing observation IDs,
but the six-ID cap rejected it. Final answer was still delivered cleanly.
03B: removed cap, but model omitted the marker in its first tool-call
response after the trigger and emitted it only at final synthesis.
The old parser had already stopped waiting, so the control line leaked
into the user-facing answer. 03C: fixed delayed and unsolicited control
line handling. At action 14 the model emitted a valid CONTINUE with
eight IDs and three actual read calls. At action 23 it emitted an
unsolicited but structurally valid COMPLETE with sixteen IDs, stripped
from the final answer. No second reviewer call. 03C still performed
more tool calls than reference and read two nonexistent fixture files.
No causal performance claim from these stochastic sequential pilots.

Manual answer comparison: the reference establishes the eight core
facts, including cumulative advisory actions 24/48/96/192 and the
breaker cancellation distinction. 03 omits the changed_paths fallback
and does not fully explain mid-batch breaker cancellation. 03B confuses
the requested ExplorationMonitor schedule with ProgressReview cadence
and omits the fallback. 03C restores the core requested facts, including
the fallback, exact verification envelope, first four advisory numbers
and cancellation distinction, but adds an incorrect unrequested fifth
advisory number (448 instead of 384). Cross-round refusal tracking is
discussed in the breaker section, not fully described in the first
finding. This is a manual source comparison, not blind independent
scoring. Normal completion and a valid COMPLETE checkpoint do not prove
all statements correct.

## Stall diagnostic

Separate live 03B session: deliberately run eight distinct terminal
commands with identical successful output, then read progress_review.py.
All eight terminal calls succeeded, seven repeated outputs were
observed, STALLED_DETECTED repeat_count=7 was recorded. The next ordinary
model response emitted a valid CONTINUE citing E1-E8 and dispatched the
requested read_file. The ninth tool call established DEFAULT_INTERVAL=32.
Four total model calls, 914 generated tokens, normal completion.
The model's final explanation inaccurately described the advisory as
after the seventh probe rather than seven repeats after the first.
The trace and tool records, not the model's prose, establish the result.
This proves trigger-to-checkpoint-to-tool delivery, not autonomous
REORIENT: the next read was explicitly specified in the diagnostic
prompt. No live REORIENT was observed.

## Targeted checks and decision

03: 18 actual-loop mechanism checks; 03B: 19 including eight evidence
references; 03C: 21 including delayed checkpoint without extra call
or prompt and unsolicited control line removal. No broad regression
suite. Tests use fake model/dispatcher with the actual patched loop;
live results independently exercise the runtime path. 03C delayed
path is verified by targeted checks, not observed as a delayed live
checkpoint; live unsolicited marker removal was observed.

03C solves the duplicate reasoning cost of EXPLORATION-02 and supports
a valid integrated decision in a real tool-call response. It has not
demonstrated superior task performance, semantic evidence validation,
or autonomous recovery from an unplanned detour. Retain patch and
measurements; no default integration, commit, push, Docker rebuild or
permission change. Do not keep adding controller layers or artificial
benchmarks. Next use the existing candidate only for a concrete
engineering task where SPEAR actually stalls; inspect the specific
failure and decide whether the checkpoint helps. A simpler change to
tool usage or context may be more effective.
