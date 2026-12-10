# H6: Experimental and causal reasoning

H6 complements H1 verification contracts, H2 strategy advice, H3 focus,
and H4/H5 objective review and project knowledge. It is not a verifier.

Live coding prompts offer a short experimental method for nontrivial
failures. A bounded per-turn monitor observes completed terminal calls,
including nonzero exits. It compares exact command text, requested starting
directory and timeout (fingerprinted together with a process-local key). It tracks the carried export
snapshot separately; unknown or changed snapshots are explicitly named.
Tilde paths with ambiguous sandbox HOME and incomplete shell snapshots
are not comparable. No raw command, environment, or output is added to
the causal trace. The trace links the original call IDs and exit codes
with observed mutation generations and the comparison category.

The monitor gives at most two initial-failure, three repeated-failure
eight exit-transition, two ambiguous-status and two unexecuted-check advisories
per turn, with a 64-identity LRU.
These are limits on advice, not on actions. The original tool response,
permissions, tool budgets, and verification verdicts are unchanged.
No extra model call is made. Replay turns do not receive H6 prompt
guidance or advisories. Set SPEAR_CAUSAL_REVIEW=0 before starting the
session to disable H6 guidance and monitoring.

Known masked-success hints and trailing status-print/fallback patterns are
treated as inconclusive and do not replace a baseline. This is a heuristic,
not a complete shell parser; prefer direct checks that preserve the real exit.
Refusals, timeouts and incomplete shell results receive advice without
creating a baseline or inventing an exit code.
A nonzero exit is not necessarily a failure of the task (e.g. grep with
no matches or an intentional negative test). A zero exit is not proof of
the intended behavior. Identical exit codes do not prove identical
diagnostics. Observed generation is not a complete environment or
filesystem snapshot: generated files, caches, concurrent actors,
dependencies and external state may change without a generation change.
The environment fingerprint describes only carried exports, not the
complete effective sandbox environment. A comparison is a lead for
reasoning, not a causal verdict. The monitor never requires a rollback,
a particular test or a hypothesis declaration.

## Evaluation

Use matched disposable workspaces with identical initial content, model,
reasoning budget, rules, skills, corpus, tools and acceptance contract.
Run the same task in fresh sessions with SPEAR_CAUSAL_REVIEW=0 and =1
(operator sets the environment before launching each). Repeat with
different tasks and run order; independently validate the final artifact.
Compare task success, tool calls, elapsed time, tokens, repeated failing
commands, unrelated modifications, and whether the claimed cause is
supported by the experiment. Inspect causal_review trace events and
actual tool results. Scripted tests prove wiring and observed comparisons,
not improved model reasoning. Live A/B measurements are required for
claims of improved autonomy or efficiency.
