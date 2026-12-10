# H7 — Observational trajectory memory

H7 is online, non-parametric experience reuse. It does not fine-tune the
model, promote facts into workspace knowledge, change authorization, or
modify the task's verification verdict.

## Capture and reuse

The live coding core observes actual tool records. Counts distinguish
refusals, incomplete executions, possibly masked zero statuses, completed
nonzero/zero statuses, observed mutation actions, relevant per-action
verification and completed model calls. The controller records the episode
once at the final task boundary (including deferred completion, failure,
interruption and blocked completion). The core verdict and task status are
separate. No legacy trajectory is backfilled or assigned an invented label.
A replay does not read or write this memory.

The local SQLite file `$STATE_DIR/trajectory-learning.sqlite3` retains the
latest 128 episodes per canonical workspace path, idempotent by task ID.
A record contains at most 64 token digests, counts and up to three direct
relative .sh invocations. No raw request, output, arbitrary command or
assistant answer is stored here. Token hashes are not anonymization.
Existing raw audit/training archives remain separate.

A direct script candidate must have an observed unmasked completed exit,
no observed mutation in that call, a root-relative plain path, and a
bounded regular file fingerprint. Symlink components are rejected. Only
completed tasks offer candidates. A post-call fingerprint is not proof
that the same bytes ran, and matching the current script does not establish
that its dependencies, environment or project revision are unchanged.

At most two relevant past episodes are included as advisory context using
lexical token-digest similarity (Jaccard plus bounded short-query coverage). One slot can be reserved for a relevant
episode with a still-current script fingerprint. Fixed guidance addresses
observed status masking and refusals. The model must still decide relevance,
inspect the procedure and execute a new check under normal permissions.
Neither low action count nor exit zero establishes task success.

## Operator interface

- `/trajectory`: inspect the five latest validated observations in this workspace.
- `/trajectory <query>`: inspect the same bounded recall used by the model.
- `SPEAR_TRAJECTORY_LEARNING=0`: disable automatic capture and recall in new
  sessions; inspection remains available.

Storage errors are nonfatal and reported. SQLite is independent of the
history Chroma index. Current limitations: lexical rather than semantic
matching, no general command synthesis or replay, no causal proof from
episode comparisons, no learning from legacy/noncoding tool paths, no
automatic fine-tuning, and no tamper-proof attestation of the local database.
The per-workspace retention bound is not a global disk quota.
