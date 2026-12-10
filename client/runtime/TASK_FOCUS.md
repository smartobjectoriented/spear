# Advisory task focus (H3)

The intervention scope is a policy for reasoning about the task, **not a
security boundary**. It is independent of the existing authorization
mode, capabilities, filesystem mounts and network policy. It does not
refuse, confirm, stop, roll back or change the verdict of any tool call.

Before a task, the operator may enter:

```
/scope {"id":"OC-03","objective":"Make the native regression test durable","focus":["linux/usr/target/components/lctp/tests/native/"],"non_goals":["Repair unrelated EtherCAT build failures"]}
```

Only id and objective are required. Focus paths are initial expectations,
not an allowlist. A trailing slash denotes a subtree. The scope applies
to the next task in the same project; /scope off clears it. It is not
persisted across restarts.

The model receives the objective, focus and non-goals. It is encouraged
to explore and build normally, make justified extensions where necessary,
and report unrelated findings rather than automatically repair them.

The coding runtime also sends a non-blocking advisory after a newly
observed project change outside the initial focus. The original tool
record and verdict are unchanged. The monitor deduplicates a bounded
number of observed paths. It is not a complete filesystem audit: shell
writes not observed by the existing evidence machinery, external roots
and resumed sessions are not comprehensively monitored. Other runtimes
receive the prompt guidance, not this coding-loop observation mechanism.

The existing H1 contract and H2 exploration monitor remain independent.
No sandbox, filesystem authorization, command policy or capability
change is introduced by H3.
