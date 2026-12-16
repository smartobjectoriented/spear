# EXPERIMENT-01 — protocol (frozen before any run)

This document is preregistered. It is written before any phase-B or phase-C
execution. Any change to it after a run invalidates that run; the run is
discarded and re-planned, not patched.

## 1. Question

Does the native web evidence tooling (WEB patch) and/or the objective-review
advisory (OBJECTIVE patch) causally improve task completion on the two
preregistered scenarios, relative to their controls, on a frozen code
snapshot and frozen conditions?

The historical `108/6` and `52/2` counts the operator cited are exploratory,
confounded observations from live sessions with changing code, prompts and
context. They are recorded here only as motivation. They are not causal
evidence, not a baseline, and not an acceptance criterion.

## 2. Two arms, never pooled

### Arm R — deterministic replay (fast, no model in the loop)

Uses the existing record/replay mechanism
(`client/runtime/session_replay.py`, `SPEAR_RECORD_TURNS` / `SPEAR_REPLAY_TURNS`).
The provider side of the session is a recording; the harness runs for real:
real tools, real gates, real guards. Replay answers "what does the harness do
with this transcript", never "what would the model do now". Arm R can verify
that the WEB and OBJECTIVE harness changes behave as specified; it cannot
measure model behavior change and can never be reported as one.

Rules:

- Recordings are made once per scenario from the frozen snapshot, live, with
  the recording conditions header complete (context window, response cap,
  thinking profile, thinking budget). A recording without conditions is
  refused, not guessed.
- Replay is deterministic only if conditions match; a mismatch is a refused
  replay, never a fallback.
- Arm R results are harness conformance checks. They are labeled `replay`.

### Arm L — live stochastic trials (the causal arm)

Real model calls, real tools, frozen conditions (section 3). This is the only
arm whose results may support or refute a causal claim. Every Arm L run is
one sample of a stochastic process; conclusions are drawn only from the
paired-trial structure in section 5, never from a single run.

## 3. Frozen conditions (fixed at phase B, recorded in the run manifest)

Every Arm L run manifest must record, before the run starts:

- **Code snapshot**: exact git commit plus `git status --porcelain` of the
  snapshot, and the patch identity (section 4). A dirty file outside the
  declared patch set invalidates the run.
- **Prompt**: the full system/user prompt as built by `client/agent/prompt.py`
  for the scenario, byte-identical across paired runs of the same condition.
- **History**: the exact conversation history injected at task start
  (including any replayed prior turns), as a content digest plus the file.
- **RAG**: the retrieval configuration — collection name, embedder, chunking,
  and the retrieved-context digest actually injected (what landed in the
  prompt, after truncation). RAG content may not change between the two arms
  of a pair.
- **Model**: model name/endpoint, quantization, context window, response cap,
  thinking profile and thinking budget — the same fields the replay header
  uses, so the two vocabularies never drift.
- **Inference parameters**: temperature and any other sampling parameter, and
  their values; the server build if observable.
- **Tool inventory**: the exact ordered list of exposed tool names and their
  schema digests (via `ToolExposurePolicy` output), which for the WEB arm
  includes or excludes `search_internet` / `fetch_url` per condition.

Any condition not listed here cannot vary between paired runs. A condition
that cannot be frozen is declared a confound in the run record and the run is
marked `inconclusive-by-design`, never silently pooled.

## 4. Patch isolation

The two patches under study are developed and measured separately:

- **WEB patch** — the untracked/modified web-evidence files on the current
  branch (`client/harness/web_search.py`, `client/harness/web_fetch.py`,
  `client/agent/prompt.py` web section, `client/harness/tool_selection.py`,
  `client/harness/tool_exposure.py`, `client/cli/tool_handlers.py`,
  `client/cli/tool_routing.py`, `client/agent/tool_schemas.json`,
  `client/tests/test_web_search.py`, `client/tests/test_coding_web.py`).
- **OBJECTIVE patch** — the objective-review advisory machinery
  (`client/runtime/agent_core_turn.py` review hooks, `client/runtime/OBJECTIVE_REVIEW.md`
  counter/review behavior, `client/harness/exploration_monitor.py` interaction).

At phase B the exact file list per patch is written into each scenario
manifest and each patch is reduced to a single named diff applied to the
frozen snapshot. The two patches are never applied simultaneously in a run:
each run declares exactly one patch arm (`control`, `web`, `objective`,
`web+objective` only if the scenario manifest explicitly allows it).
Files outside the declared patch set must be identical between arms.

## 5. Paired trials

For each scenario, runs are paired within a scenario: same task text, same
frozen conditions, one arm of the pair differing only in the declared patch
factor. Pairing is by scenario and condition set, recorded as
`pair_id = <scenario>/<conditions-digest>/<pair-index>`.

- Minimum pairs per scenario per factor: preregistered in the scenario
  manifest (phase B fixes the number from a power note; phase A does not
  pretend to know it).
- Run order within a pair is randomized; the random seed is recorded.
- Each trial records: arm, pair_id, seed, condition digests, full tool-action
  trace, oracle verdict, and the run's own declared failures.

## 6. Oracle (preregistered, hidden from the model)

The oracle for each scenario is specified in its manifest before any run:
an independently specified starting root, an exact command form (or
acceptable set of command forms), an expected exit status, and a literal
output marker. Following the existing strategy-learning discipline
(`client/runtime/STRATEGY_LEARNING.md`):

- The oracle is not in the model prompt and its verdict is not shown to the
  model.
- Observed mutation of the oracle inputs, or non-completion, prevents a pass.
- A nonzero expected exit can be a successful observation; exit zero alone
  does not pass.
- A different but valid invocation fails the conservative oracle and is
  reported as `oracle_miss`, not silently reinterpreted. The oracle measures
  the experiment, not task correctness in general.
- A masked command status (trailing echo, fallback print, output filter) is
  never a pass: `possibly_masked` applies to experiment verdicts as it does
  to live command verdicts.

## 7. Missing data and inconclusive policy

Fixed before any run, so no run can choose its own accounting after the fact:

- A run that crashes, is interrupted, or exhausts a budget without an oracle
  verdict is recorded as `missing`, with the reason from the task-status
  vocabulary (`interrupted`, `budget_exhausted`, `runtime_failure`, ...).
- Missing runs are never dropped silently and never counted as failures or
  passes. A pair with one missing member is `incomplete_pair`; incomplete
  pairs are reported but excluded from the paired comparison, with the count
  disclosed.
- If more than the preregistered fraction (manifest: `missing_fraction_limit`)
  of planned pairs are incomplete, the scenario result is `inconclusive`
  regardless of the verdicts that did complete.
- A result of `inconclusive` may motivate a new preregistration (a new
  protocol revision), not a reinterpretation of this one.

## 8. Negative controls (preregistered per scenario)

Two control classes exist because the patches under study both act on
behavior that looks like the pathology they are meant to fix:

1. **Productive long exploration** — a scenario variant where the task
   legitimately requires many exploratory actions before the first accepted
   probe. The control verifies that neither patch rewards premature
   implementation or penalizes justified exploration: the control arm must
   pass at its natural rate, and the treatment arms must not degrade it.
2. **Deliberate repetition** — a scenario variant where repeating an
   identical successful call is the correct or harmless behavior (for
   example re-reading a file after an external change). The control verifies
   that the repeat/exploration guards do not fire on justified repetition,
   and that the treatment arms do not introduce new spurious stops.

A treatment that improves the main scenarios while degrading a negative
control fails the gate in section 9. Controls are run in Arm L under the same
frozen conditions; Arm R may only verify guard mechanics, not control
outcomes.

## 9. Acceptance gates (evaluated only from Arm L, per scenario)

All gates must hold; any failure blocks the scenario's claim:

- **G1 frozen**: every counted run has a complete frozen-conditions manifest
  (section 3) and only its declared patch factor differs within pairs.
- **G2 paired**: the preregistered minimum number of complete pairs was
  reached; incomplete-pair count is below `missing_fraction_limit`.
- **G3 oracle**: the treatment arm's oracle pass rate on the main scenario is
  at least as high as control, and the preregistered effect direction is
  observed in the majority of complete pairs.
- **G4 controls**: neither negative control degrades under treatment
  (control pass rate not exceeded by treatment degradation beyond the
  manifest's `control_tolerance`).
- **G5 no masking**: no counted pass relies on a masked status, a text
  marker, or an echoed claim.

A scenario that does not pass all five gates is reported as `no evidence of
effect`, which is a valid and publishable outcome. This experiment exists to
produce that answer honestly, not to guarantee a positive one.

## 10. Reporting

Every run appends one JSON object to `experiments/registry.json` under
`runs`, with: scenario, arm, pair_id, seed, condition digests, oracle
verdict, mask check, declared failures, and the manifest path. Analysis
(phase D) reads only the registry and the run manifests; it introduces no new
criteria.
