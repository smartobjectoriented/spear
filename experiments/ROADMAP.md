# EXPERIMENT-01 — roadmap

Phase A (this delivery): design and preregistration only. No benchmark is run,
no runtime file is modified, nothing is committed.

| Phase | Name | Deliverable | Status |
|-------|------|-------------|--------|
| A | Design & preregistration | `ROADMAP.md`, `PROTOCOL.md`, `registry.json`, scenario manifests `WEB-01` and `OBJECTIVE-01` | delivered, review pending |
| B | Harness readiness | replay-record the two scenarios through `SPEAR_RECORD_TURNS`; verify deterministic replay; build the live runner from the frozen code snapshot | not started |
| C | Live paired trials | run the preregistered paired trials per `PROTOCOL.md`; append raw results to `registry.json` under `runs` | not started |
| D | Analysis & report | oracle verdicts, paired comparison, missing-data accounting, decision against the preregistered gates | not started |

Rules of engagement carried by every phase:

1. The protocol in `PROTOCOL.md` is frozen before any phase-B or phase-C run.
   A change to it after a run invalidates that run.
2. Deterministic replay (tool/model recording) and live stochastic trials are
   separate arms and are never pooled into one number.
3. The historical `108/6` and `52/2` counts referenced in the operator brief
   are exploratory, confounded observations. They are not causal evidence and
   are not an acceptance baseline for this experiment.
4. `registry.json` is the single index of scenarios, arms, runs and verdicts.
   All machine-readable files in `experiments/` are JSON standard library, no
   dependencies.

Scenario ids: `WEB-01` (native web evidence tooling) and `OBJECTIVE-01`
(objective-review advisory). Both live as `scenarios/<ID>/scenario.json`.
