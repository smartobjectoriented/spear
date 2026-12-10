# Knowledge delivery and objective review (H4/H5)

## RAG delivery

Selected retrieval is carried separately from project rules into the coding
prompt, including mixed implementation phases. Search results are evidence,
not instructions. They may be stale and need verification in the current tree.

A corpus may declare shared_families in its registry entry. It is federated
with projects explicitly declaring one of those families, without making it
a global shared corpus. Existing shared and explicit --with/--without
semantics are preserved. Example operator registration (the collection name
must be verified against the actual index):

    /corpus add infrabase /corpora/soo/infrabase --collection adhoc_89fd8405 --family infrabase --share-family infrabase

This is an example of a deployment-specific existing index, not a built-in
corpus or a portable collection name. Registering a tree follows the existing
workspace behavior for registered roots; no authorization policy is changed.

## Objective review

Implementation turns receive a short non-blocking review every 32 observed
tool actions, including when mutations reset the H2 exploration monitor.
Counters distinguish observed changes, successful current-generation checks,
failed actions and observed changes outside an optional H3 focus. They are
activity indicators, not a semantic progress score. The model is asked to
relate its evidence and remaining hypotheses to the original objective.
There is no new model call, action limit, permission check or rollback.
The original tool observation is unchanged.

## Project knowledge

Use the existing workspace knowledge store and its source validation,
provenance, conflict and lifecycle mechanisms. The coding runtime can
propose its first fact even when the store is empty. A proposal remains
inert until the operator accepts it. Source-verified facts can be added
through the existing operator command with a file and a quote. No separate
memory store or automatic promotion of model claims is introduced.

The review cadence and learning hint are hypotheses about better agent
behavior; live task comparisons are needed to measure their effect.
