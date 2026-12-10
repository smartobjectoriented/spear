# Task-scoped verification (H1.4)

The operator may arm a one-shot contract before the next coding task:

```
/contract {"id":"example","checks":[{"id":"focused","required":true,"scope":"specific behavior","command":"python3 -B -m unittest tests.test_example"}]}
```

`/contract off` clears it. The declaration is bound to the current project
root and is not a model instruction or model tool. It is consumed by the
next task. It is not persisted across session restarts.

The coding runtime executes the exact declared commands after the final
recorded source epoch. Checks run through a source-read-only, offline
sandbox with temporary storage; no unconfined fallback. Exit zero is
accepted only when the runner carries the actual integer exit code.
Infrastructure failures and missing exit status cannot pass.

An explicit contract suppresses only auto-probed project commands.
Configured project checks and other existing verification gates remain.
A configured failure is reported, not an automatic invitation to repair
unrelated code when a task contract is active.
The contract result is displayed separately from generic verification:
a scoped pass does not establish full project correctness. A failed,
missing, stale or incomplete declared contract vetoes verified completion
and leaves the checkpoint active. A failed optional check is still a failure.

The cache is bound to the recorded mutation generation and source epoch.
The executor cannot write the delivered source; this is not a guarantee
against concurrent external edits by another process. The initial CLI
integration is for coding turns, not normative/legacy turns or resumed
session snapshots. An unevaluated contract blocks completion.

The operator is responsible for selecting relevant independent checks and
for not using commands that mask their own exit status.
