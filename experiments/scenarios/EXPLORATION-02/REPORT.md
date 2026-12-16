# EXPLORATION-02 — structured exploration controller, pilot results

Date: 2026-12-11. Decision: do not integrate either candidate into the
reference harness. Retain both patches as reproducible experimental artifacts.

## Experiment and implementation

The scenario.json contract was written before the first live run. The
baseline was the existing dirty working tree, not HEAD alone. The two
candidate files changed the coding loop and its runtime integration, plus
one new exploration_controller.py module. Both candidate snapshots were
created with spear-chat-source; the working-tree runtime files were
restored and SHA-256 checked before the live requests. The candidate
module was removed from client/runtime after each snapshot. No changes to
authorization, network access, hard guards, or canonical completion logic.

At the end of a batch, an existing periodic review or stall event triggers
one no-tool reviewer call, coalescing triggers in that batch. The reviewer
receives objective, acceptance criteria, canonical-status observations,
previous decision and evidence references. It returns a structured
CONTINUE/REORIENT/COMPLETE/BLOCKED recommendation. The deterministic
validator checks the shape, cited IDs, required fields, and successful
evidence for COMPLETE. It does not establish semantic truth. A valid
recommendation is appended to the last model-visible tool message; the
canonical ToolRecord remains unchanged. Invalid review falls back to
the existing advice. The review consumes a model round and is skipped
after cancellation, hard halt, or exhaustion of the tool/round budget.
Review calls are separately identified in runtime trace and counted in
total model calls. No extra review is run in replay; candidate recordings
are not established as replay-compatible. The experiment does not
change task success or force completion.

## Deterministic checks

V1 controller_checks.json records 14 targeted checks (no broad suite):
no trigger, 120 observations permitted, trigger coalescing, bounded
selection, invalid/unknown refs, malformed JSON, required action,
completion with unresolved facts, unknown decision, blocker shape,
valid reorientation/completion/blocker, failed-only completion rejected.
V2 evidence_checks.json confirms all forty 4000-character results are
preserved without a second truncation, and a 120-observation sequence
is selected within the 180000-character review budget with omitted IDs
explicitly identified. This bounds reviewer input, not agent exploration.

V2 check_loop.py runs the actual patched coding loop with a fake model
and dispatcher. Nine checks passed: review only after the full batch,
counts as a round, canonical record unchanged, model-visible advice,
no review at tool or round limit, after hard halt or cancellation,
and no round consumed without a trigger. These are narrow mechanism
checks, not a full integration/regression suite.

## Live results

All three runs used the same eight-fact read-only prompt, cwd
/opt/llm/spear, fresh sessions, tool budget 40, Qwen4-35B-A3B Q8,
1048576 context, bounded thinking 12288, recording alias qwen3.
The exact source snapshot and audit IDs are in pilot_metrics.json.
V2 was a sequential refinement against the same earlier baseline,
not an independently randomized paired trial.

| Metric | Baseline | V1 | V2 |
| --- | ---: | ---: | ---: |
| Tool calls | 21 | 39 | 30 |
| Successful tool calls | 21 | 39 | 28 |
| Failed tool calls | 0 | 0 | 2 |
| Model calls, including reviews | 17 | 28 | 15 |
| Reviewer calls | 0 | 3 | 2 |
| Valid reviewer decisions | n/a | 1 | 2 |
| Completion tokens | 4816 | 15801 | 10806 |
| Reviewer completion tokens | 0 | 9899 | 7681 |
| Sum of prompt tokens | 279500 | 1325176 | 554260 |
| Normal completion | yes | yes | yes |

All three finished normally and no mutation tool was invoked. The
baseline used 11 terminal commands, one search and nine reads; V1 and V2
used native read/search tools. Thus tool strategy differs; raw call
counts are not interchangeable with work or quality.

Strict answer oracle: none of the three is a full pass. Baseline fact 4
misstates the first gap after action 24 (it is 24, not 48). V1 omits
the implementation-only activation condition in fact 4 and the still
emitted observer notice in fact 6; fact 2 conflates the observed-change
boolean with the source of changed_paths. V2 again misstates the first
gap (48 instead of 24), does not fully state the implementation-only
activation condition, and omits the cross-round trackers in fact 1.
These are manual source comparisons against the preregistered rubric,
not a blind independent scoring exercise. All three answers contain
substantial correct findings; normal completion alone is not acceptance.

## V1 failure mechanism

V1 reviews at actions 14, 24, 38. First CONTINUE decision was valid
but listed all eight facts as unresolved. Two later REORIENT decisions
were rejected. Re-running validation against the recorded JSON and
known IDs identified the exact shape failures: review 2 remaining
item length 737 exceeds 600 and next_action 1305 exceeds 1200;
review 3 next_action 1299 exceeds 1200. Both fell back safely.
The reviewer repeatedly interpreted its own head/tail truncation
as missing evidence in the main agent's history. This encouraged
rediscovery. It also generated lengthy summaries instead of a concise
discriminating action. No causal attribution of the entire performance
difference is justified by one stochastic pair.

## V2 refinement and result

V2 removes the second truncation of ordinary tool results (per-result
limit 16000, total selection target 180000 characters), labels omitted
IDs, tells the reviewer not to request rereads solely due to its own
missing context, and requests a concise JSON contract. The validator
limits are unchanged; invalid reason is recorded in trace. The two
reviews at actions 12 and 25 were valid CONTINUE decisions, reducing
reported unresolved facts from three to two. After the first review,
the executing model searched the exact progress_monitor symbols.
The second recommended the construction and callback call sites.
V2 finished after 30 calls, versus V1's 39, but remained worse than
the baseline's 21 on tool count and generated 2.24x baseline tokens.
Reviewer tokens alone were 71% of V2 generated tokens. This is a
promising mechanism correction, not evidence of net efficiency.

## Confounds and limits

One live baseline and one run per candidate, no fixed inference seed,
no active RAG in this workspace, and no full freeze of server sampling
configuration. The candidate experiment files were present in the
checkout, and V2 broad searches actually returned snippets from those
files (E1/E2). This is source-corpus contamination; V2 reviewer noted
that a patch script was not proof of the original call site. It prevents
a clean causal comparison. Future experiments must put experimental
artifacts outside the searched workspace or use identical immutable
source fixtures in all arms. The reviewer's selection is bounded by
characters, not exact token counts, and can omit relevant evidence in
long runs. Candidate replay and training integration remain unvalidated.
No implementation-task or long productive live negative control was
run. The synthetic 120-action control proves absence of a new hard
limit, not preservation of live model performance.

## Decision

Do not merge V1 or V2. Both patches and recorded decisions are kept.
The validated useful part is the structured decision contract and
batch-boundary integration. The separate reviewer duplicates reasoning
and can lose context. Next candidate should evaluate a compact,
objective-bound checkpoint in the executing model's existing context,
rather than a second model reasoning over reconstructed evidence.
First freeze a source fixture and an exact independent oracle; compare
normal completion, factual correctness, and total cost. Use a structured
checkpoint only when triggered, not a new general read cap. Keep
existing tool permissions and canonical evidence semantics. If the
model cannot reliably emit a compact structured checkpoint alongside
its normal action, treat that as an experimental failure rather than
silently enforcing a brittle format.

## Reproduction

V1 and V2 directories contain scenario.json, build_candidate.py,
exploration_controller.py, candidate.patch, candidate_manifest.json,
pilot_metrics.json and review_decisions.json. V2 also contains
check_loop.py, loop_checks.json and evidence_checks.json. Candidate
patches apply against the recorded original file hashes, not arbitrary
HEAD. Use git apply --check before any installation. The live audit
records remain in the SPEAR audit/bridge stores. No commit, push,
Docker rebuild or broad regression run was performed.
