# EXPLORATION-01 — causal investigation, 2026-12-11

## Status

Diagnostic pilot completed; no permanent runtime change, no commit or image
rebuild. The evidence supports an architectural diagnosis, not a statistical
claim about the model. The original EXPERIMENT-01 protocol and its baselines
were not changed. This is a separate scenario.

## Mechanism under investigation

The ordinary coding core uses agent/loop.py to select and dispatch model
proposals. runtime/agent_core_turn.py records canonical tool effects, then
aggregates advice from harness/exploration_monitor.py,
runtime/progress_monitor.py, runtime/progress_review.py, scope, causal review
and optional learning. The callback appends "[Harness advisory]" to the
model-visible tool content, not the canonical result. The next model call
can ignore it. A batch already proposed can continue before the model sees
the advice. Hard stops are distinct mechanisms.

The standalone_self_improvement lexical classifier is a bundle: unbound
GENERAL scope, suppression of project RAG/injected history/workspace
knowledge text, no trajectory recall or collection, source-specific
instructions, review interval 12 instead of 32. It does not select a
different model or exploration engine.

## Historical failure (ordinary documentation maintenance)

Exact audit session session_d64acfea08bf41199bff1cbf4f8aa914,
bridge afe71b77cb38, task task_edc52e62a7cc49d1aa475bf26151412e:
109 calls (66 reads, 40 searches, 3 terminal), 108 OK, one failed,
no mutation tool, interrupted. 29 repeated successful result excerpts;
the result comparison uses the audit representation, which may be truncated.
The trace independently confirms STALLED_DETECTED, advisory_only=true,
repeat_count=7, at action 92. The console shows exploration advisories at
24/48/96 and objective reviews at 32/64/96. The stall was in a batch of
actions 91–93; 16 further calls (94–109) were selected after the model
could see the stall advisory. No write occurred.

The planning service was invoked once; its model returned fenced JSON.
PlanningService.create uses json.loads(turn.text) without stripping fences.
The trace contains plan_created started but not a successful plan_created.
Thus a planning attempt occurred, but an applied plan cannot explain this
failure. Do not infer causation from the proposed plan.

Second ordinary documentation task, exact audit
session_a15dd0d054984a0e961f862a8f4636aa, bridge 326a145aa781:
102 calls, first mutation-tool invocation 49, 22 write/patch calls, 101 OK,
one failed, interrupted. Trace has 21 verification invalidations, no
STALLED_DETECTED. It did make changes; it is not equivalent to the first
failure. Its results were not judged against a complete acceptance oracle.

Important bridge evidence issue: querying tool_results by either of the
two concurrent documentation bridge session IDs returned the same aggregate
211 calls. Use exact audit_session IDs to disambiguate. The model_turns
and trace recordings were session-specific and their counts matched the
individual audit sessions. This is a separate bridge attribution defect.

## Pilot 1: full standalone classifier bundle

Predeclared in scenario.json. Same request, cwd, fresh session, budget 40,
Qwen4-35B-A3B Q8 (recording alias qwen3), 1048576 context, response cap
49152, bounded thinking 12288. Source snapshot A 167cf7c1687e338c;
B 16f4c1a4e904f629 with only standalone_self_improvement returning False.
The original source was restored byte-for-byte before either model run.
The workspace had no indexed RAG, so this comparison does not exercise
suppression of an active index. B recorded a trajectory; A did not.

| Arm | Calls | Model calls | Completion tokens | Sum of prompt tokens | Stop |
| --- | ---: | ---: | ---: | ---: | --- |
| A, recognized | 12 | 7 | 1382 | 82831 | completed |
| B, disabled | 18 | 9 | 1429 | 203699 | completed |

Both answered the six questions, without mutation. A's sixth answer
imprecisely described the appended advisory as a separate field; B
correctly cited loop.py's append operation, but used the documentation
rather than the implementation for the novelty claim. Neither is a
perfect strict source-only oracle pass. A emitted a review at 12;
B never reached 32. A used fewer calls in this pair. The bundle is not
shown to cause excessive exploration; neither arm is a statistical estimate.

## Pilot 2: review cadence only

Predeclared in cadence_pilot.json. Both arms recognize standalone
self-improvement, have the same guidance/context policy, no trajectory
recall/collection. D snapshot 03261a32a38eee67 changes only the construction
of ProgressReview to the default interval 32; C snapshot 167cf7c1687e338c
uses 12. Original source restored before the model runs. Order D then C.

| Arm | Calls | Model calls | Completion tokens | Failed calls | Reviews | Stop |
| --- | ---: | ---: | ---: | ---: | --- | --- |
| C, 12 | 40 | 28 | 10369 | 1 | 12,24,36 | tool_budget_exhausted |
| D, 32 | 40 | 16 | 5340 | 7 | 32 | tool_budget_exhausted |

Both gave substantial answers to the eight source questions during the
forced summary, but both fail the preregistered normal-completion gate.
More frequent reviews did not produce convergence in this pair. C used
more model calls and completion tokens but had fewer failed calls.
No causal estimate of cost or quality can be made from one stochastic pair.
The model alias in the recording is not proof of a different model:
the startup banner and all recorded profile fields agree.

## Deterministic counterexamples

Run client/bin/python experiments/scenarios/EXPLORATION-01/diagnose_monitors.py
from the checkout. It imports the actual three monitor classes and exercises
synthetic observation sequences; it is not a model replay or a regression
suite. See monitor_counterexamples.json. Seven cases reproduce:

- 120 distinct irrelevant successful outputs: no stall, exploration
  advisories at 24/48/96, periodic reviews at 32/64/96.
- 120 identical outputs under different commands: stall advice once at
  action 8 (first output is new, then seven repeats); no renewed stall
  advice despite a final streak of 119.
- Six repeats followed by a new result, repeatedly: no stall, max streak 6.
- An unrelated mutation every 23 actions: no exploration advisory, even
  though the task objective is not advanced.
- Read-only research with distinct irrelevant results: exploration monitor
  disabled, no stall; periodic review only.
- 120 failures: stall advice once at action 7.
- Changing the review interval to 12 increases review frequency, but
  leaves the novelty signal unchanged.

These are structural limitations of the current monitor semantics.
They do not establish that a real model will ignore every advisory.

## Decision and next experiment

Do not lower the review interval further or impose arbitrary global read
limits. Preserve permissions, native Web access and productive long
investigation. The central problem is that the feedback path measures
activity/novelty and emits advice without a closed-loop assessment of
objective progress. A mutation is not necessarily relevant; a new hash
is not necessarily useful; a repeated result can be legitimate.

EXPLORATION-02 candidate (not implemented): separate deterministic
observation from a structured, objective-bound exploration decision.
Track outstanding acceptance criteria and evidence references, and trigger
a focused review at a natural batch boundary on repeated or low-yield
exploration. The review must produce a validated decision:
continue with a specific missing fact and discriminating action; change
strategy; finish with supporting evidence; or report a concrete blocker.
The deterministic controller validates schema, evidence references and
transition consistency; it must not pretend to decide semantic relevance.
Do not treat the model's own claimed success as an oracle. Start with
advisory/structured mode and compare against the current baseline, including
long productive research, repeated outputs, unrelated mutations and
ordinary implementation. Require normal completion and task correctness
before any efficiency claim. Only then consider bounded enforcement
of recovery transitions, not new permission restrictions.

## Reproducibility and limits

The scenario manifests and metrics files record exact prompts, arm
definitions, session/audit IDs and profile fields. The model responses
and raw tool results remain in the existing audit/bridge stores. We did
not fix the inference seed or freeze the full server sampling configuration,
and the first pilot B wrote normal trajectory metadata to the existing
store. The two pairs are diagnostic pilots, not a randomized benchmark.
No broad unit tests were run. No source changes were retained; both
temporarily changed files were restored and their SHA-256 verified.
