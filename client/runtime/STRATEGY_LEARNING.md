# H8 — Supervised strategic learning pilot

H7 recalls individual observations. H8 compares observed strategies on
independently specified experiments, then transfers a strategy hypothesis
to a different case in the same workspace and family.

## Experimental contract

The operator arms a one-shot experiment before the ordinary task:

    /strategy {"case":"ethercat-evl","family":"focused-check","mode":"baseline","commands":["./spear-private/build-ethercat-check.sh","sh spear-private/build-ethercat-check.sh"],"expected_exit":2,"marker":"xenomai/rtdm/driver.h: No such file or directory"}

Use `mode:"adaptive"` for the learned strategy arm. Both arms omit H7 recall
but retain H7 capture and H6 causal review. The hidden oracle is not in the
model prompt. It is evaluated against a completed, unmasked terminal record
with the expected starting root, exact command alternative, exit and literal
output marker. Observed mutation or non-completion prevents a pass. A
negative expected exit can be a successful observation; exit zero alone
does not pass. A different but valid invocation can fail this conservative
oracle. The oracle is an experimental measurement, not a task contract,
authorization, full correctness proof or complete filesystem attestation.

The experiment is consumed by the next prepared task and discarded if the
workspace root changes. It applies only to the live coding core. Use
`/strategy` to inspect recent trials, `/strategy off` to clear a pending one.
No automatic application to ordinary tasks yet. An explicit experiment
enables H7 capture even if ordinary trajectory learning is disabled.

## Strategy selection

Classify actual actions, not model claims: focused (accepted probe first
after at most two read/search actions), exploratory (other prior actions
or more inspections), masked_first, or no_probe. The classification is
about the path to the first accepted probe, not a semantic proof of the
agent's reasoning. Record oracle hit position, final pass, task status,
tool actions and model calls. No raw oracle command or marker is persisted
in the H8 extension; its digest identifies the comparison protocol.
H7 can still retain its usual bounded script observations.

Compare only the same case and its latest oracle digest. Each compared strategy must
have at least one passing run; rank pass fraction before median action
count among passes. No-probe runs are reported but not assigned to a
successful strategy. A tie or insufficient evidence gives no advice.
Vote across cases of the same family, excluding the target case.
One pair is pilot evidence only, not a statistical conclusion.

Policy v2 adds live, advisory coaching when the learned strategy is
focused. After 3, 6, 12, ... actions without a recognized build/test-like
probe, remind the model to run the relevant check or identify the blocker.
After the first recognized completed probe, remind it to compare the
result with the objective and avoid redundant runs. The coach uses only
general tool observations, never the hidden oracle or its hit status.
The check recognizer is heuristic. All existing permissions remain
unchanged, and exploration is always available.

## Live pilot (OpenCN-NG, 2026-12-10)

Qwen4-35B-A3B Q8, 1 Mi-token context, 12288 reasoning tokens per call.
Tracked revision 190f78bd99. Existing untracked LCTP tests and EtherCAT
script were used; no tracked source changes or hardware deployment.
Counts are coding-core tool actions, not every CLI/prepass operation.

| Case | Arm | Actions | Oracle |
|---|---|---:|---|
| EtherCAT EVL | initial focused instruction | 4 | not established (wrapped status) |
| EtherCAT EVL | controlled focused | 1 | pass, exit 2 |
| EtherCAT EVL | initial source-first | 18 | not established (different command form) |
| EtherCAT EVL | controlled source-first | 4 | pass, exit 2 |
| Kconfig arm64 testconfig | baseline | 12 | not established (wrapped status) |
| Kconfig arm64 testconfig | adaptive v1 | 16 | not established (different invocation) |
| Kconfig arm64 testconfig | adaptive v2 | 4 | not established (host-only invocation) |
| LCTP native regression | baseline v2 | 5 | not established (redirected output) |
| LCTP native regression | adaptive v2 | 1 | pass, exit 0 and all five scenarios |
| Kconfig host testconfig | baseline v2 | 7 | not established (trailing echo) |
| Kconfig host testconfig | adaptive v2 | 6 | pass, exit 2 and missing pytest |

The Kconfig host-only command was independently executed by the operator
and returned exit 2 with "No module named pytest". The arm64 protocol was
not retroactively changed. LCTP and Kconfig baseline/adaptive pairs used
the same task text within each protocol. The two controlled EtherCAT
calibrations deliberately induced different strategies; they are not a
randomized comparison. H7 recall was suppressed in both arms, but project
rules, RAG, knowledge, H6 and the model remained available. The pilot
does not isolate all sources of stochasticity, build cache effects or
changes to context retrieval. Do not interpret the reductions as proven
general speedups. Further randomized repeats and a frozen evaluation
corpus are needed before automatic deployment of strategy selection.
