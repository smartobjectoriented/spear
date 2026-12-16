.. _exploration:

Exploration, progress and learning
###################################

This chapter describes the current coding-core path, including the pending
working-tree changes of December 2026. It is an implementation map, not a
claim that the agent converges reliably. The same model and tool loop serve
ordinary engineering work and requests to improve SPEAR itself.

.. figure:: /img/SPEAR-Exploration.svg
   :width: 100%
   :alt: Coding-core feedback loop, evidence and advisory mechanisms

   The model chooses actions; the harness authorizes, executes, observes and
   returns results. Advisory mechanisms do not constitute a planner.

Where exploration actually happens
***********************************

There is no single exploration module responsible for all reads and searches.
The action-selection policy is the model, invoked by
``loop_run()`` in ``src/client/agent/loop.cpp``. It receives the current system prompt, history,
request, tool schemas and accumulated tool responses. It proposes one or more
calls; the loop deduplicates identical calls within a batch, validates and
dispatches them, appends results, and asks the model again. A text-only final
answer, a budget, cancellation or an enforced guard can end the loop.

``src/client/agent/integration/agent_core_turn.cpp`` is the integration point. It assembles
the prompt, connects the coding loop to SpearHost and observes canonical
execution records. The ``record`` callback updates evidence and monitoring;
``pending_advisory`` is returned to the loop through its advisory callback.
The appended advisory is guidance, not part of the original tool observation.
The underlying tool record remains available for evidence and audit.

The separately named Explorer role in the normative orchestration is an
experimental, isolated read-only role. It is not the coding loop's ordinary
exploration, and is not enabled merely because the model reads many files.

Context and objective
*********************

Before the loop, ``spear-chat/chat.cpp``, ``cli/turn_context.cpp`` and
``context/context_selection.cpp`` select workspace rules, skills, knowledge,
metadata, capabilities and retrieval. Coding retrieval is optional and may
supply leads from indexed corpora. The model can still read the current tree.
``prompt_build()`` (``agent/prompt.cpp``) assembles the coding system prompt; the integration
adds the current operator objective, explicitly subordinating earlier
conversation, recalled trajectories and internal repair to that objective.

The pending ``answer_scope_standalone_self_improvement()`` (``task/classification/answer_scope.cpp``) heuristic
recognizes certain explicit English/French requests about the agent itself,
excluding recognized referring/history expressions. For a matching standalone
request the CLI omits project RAG and injected history; turn context omits
the workspace knowledge text, and the coding integration skips trajectory
recall/collection, names the source checkout when present, and adds focused
self-improvement guidance. Unbound classification returns GENERAL for the
recognized request. This is a narrow lexical rule, not a semantic classifier,
not a new execution mode, and not a permission grant. Other project context
can remain; the actual source may be outside the writable roots. A
standard-bound request still follows its binding. The code does not
guarantee that all self-improvement requests match, or that every matching
request is correctly interpreted.

Feedback mechanisms
*******************

.. list-table::
   :header-rows: 1
   :widths: 25 43 32

   * - Mechanism
     - Observed input and trigger
     - Effect
   * - ``exploration/exploration_monitor.cpp``
     - ``ExplorationMonitor::observe()``: implementation-intent, non-read-only
       live turns; 24 actions since observed mutation or relevant successful
       verification; counts inspections, failures and repeated result hashes.
       Later advisory gaps grow, capped at 256.
     - Advisory only. Reset on mutation or qualifying verification. Novel
       reads do not by themselves reset this counter.
   * - ``exploration/progress_monitor.cpp``
     - ``progress_monitor_observe_core_result()``: hash successful nonempty raw results;
       repeated, empty or failed results are non-progress signals. Default
       ``SPEAR_STALL_THRESHOLD=8`` (stall at threshold minus one).
     - Coding path emits an objective advisory and trace at the threshold,
       not a new hard stop. The normative path uses its own observation and
       termination integration.
   * - ``exploration/progress_review.cpp``
     - ``ProgressReview::observe()``: interval counters for changes, checks,
       failures and outside-focus changes; every 32 live coding actions,
       12 for the recognized standalone self-improvement case.
     - Ask which uncertainty is resolved, whether evidence suffices, and
       what action advances the objective. No permissions change.
   * - ``exploration/task_scope.cpp``
     - ``ScopeMonitor`` observes changed paths against the initial task focus.
     - Scope advisory; separate from actual authorization and target policy.
   * - ``learning/causal_review.cpp``
     - ``CausalReview::observe()``: bounded comparisons of command outcomes,
       mutation generations and ambiguous or masked statuses. Enabled by
       default unless ``SPEAR_CAUSAL_REVIEW=0``.
     - Experimental reasoning guidance, not causal proof or a verdict.
   * - ``learning/trajectory_learning.cpp``
     - ``EpisodeCollector`` records bounded observations; ``EpisodeStore::recall()``
       retrieves eligible prior episodes for the same root and request.
     - Historical guidance, not current evidence. Live main coding turns
       with a configured store; excluded in the recognized standalone case.
   * - ``learning/strategy_learning.cpp``
     - Explicit experiment specification, oracle and recorded trials;
       comparisons of eligible episodes.
     - Optional adaptive recommendation/coaching, not automatic weight
       training or unrestricted self-modification.
   * - ``agent/hermes/tool_guardrails.cpp``,
       ``harness/safeguards/refusal_breaker.cpp``
     - Repeated non-progressing failures or refused operations; distinct
       from successful repeated reads.
     - Some guard decisions halt a turn. The refusal breaker has separate
       limits for repeated operations and capability refusals.
   * - ``agent/loop.cpp``, ``runtime/budgets.cpp``
     - Tool-call, round, context and cancellation bounds.
     - Enforced termination/handoff, not evidence of success.

A new hash is evidence of novelty, not of relevance. Conversely a repeated
read can be justified after a change or when checking a hypothesis. An
inspection count cannot measure the value of a scientific investigation.
A mutation can reset a monitor without solving the problem. The deterministic
signals therefore need to be interpreted against the objective and the
acceptance evidence. They do not choose the next useful file or query.

.. _integrated_checkpoint:

Experimental integrated objective checkpoint
********************************************

EXPLORATION-03C is a candidate retained outside the reference runtime.
The patch and recorded comparison are retained in the local experimental
archive (not part of the published runtime source), under
``experiments/scenarios/EXPLORATION-03C/`` and
``experiments/scenarios/EXPLORATION-03/REPORT.md``. The reference runtime
has been restored; no default activation is implied. The historical patch
precedes ARCHITECTURE-01 and must be adapted to the new module paths
before any future evaluation; its recorded results are unchanged.

At an existing stall or periodic-review trigger, after the current tool
batch, the candidate requests a compact ``SPEAR_CHECKPOINT`` JSON line
in the next ordinary model response. The model-visible tool messages carry
numbered observation IDs. The model proposes one of four decisions:
``CONTINUE``, ``REORIENT``, ``COMPLETE`` or ``BLOCKED``, citing
existing observations, remaining uncertainty and the next action. The
deterministic validator checks the decision's structure, references and
consistency with tool calls or final text, not the semantic truth of the
claims. Missing or invalid checkpoints do not trigger another model call,
a retry, a permission change or a new hard stop. A later control line
can be recognized without reprompting and removed from the final user
answer. Canonical tool records remain unchanged.

In the exploratory source-analysis comparison, the reference and the
three successive candidates completed normally. The latest candidate
produced valid CONTINUE and COMPLETE decisions, but used 23 tool calls
against 15 in the reference. A separate deliberate repeated-output
diagnostic with 03B exercised the stall-to-CONTINUE-to-tool path.
Twenty-one targeted actual-loop checks passed for 03C. These results
establish feasibility, not superior performance or semantic correctness.
No autonomous REORIENT in response to an unplanned detour has yet been
demonstrated. Replay and training compatibility remain unestablished.

Finalization and provenance
***************************

``agent_core_turn.cpp`` and ``agent_finalization.cpp`` connect the loop's stop
reason, canonical execution evidence and project verification to completion.
A successful command status is not necessarily a successful experiment;
a masked exit code, a stale verification generation or a model's claim
cannot substitute for current final-state evidence. The trace, session
record, result store and trajectory have different retention and evidential
roles. A local supervisor may consume them after a turn, but it does not
select the individual tool calls within that turn.

.. _exploration_experiment:

How to investigate excessive exploration
*****************************************

The hypothesis that self-improvement causes long explorations is not
established. An ordinary documentation or implementation task can also
produce long sequences of inspections. The subject of the task, its
specificity, repository size, available index, history, model sampling and
the harness's guidance are confounded in uncontrolled comparisons.

For a controlled experiment, first freeze the model and quantization,
endpoint sampling configuration, context/output/thinking limits, source
snapshot, workspace state, index, tool inventory, history and prior learning
store. Use a fixed task with a machine-checkable acceptance condition and
a fixed budget. Record the exact request and actual tool responses.

Compare paired runs with the same task and environment. To isolate the
standalone-request heuristic, compare otherwise identical harness snapshots
with only that behavior changed. To investigate task subject separately,
use matched tasks of similar complexity on SPEAR and another repository,
and explicitly record remaining differences. To investigate a monitor,
change only that monitor's advisory behavior, not permissions or the task.
Repeat live runs because model inference and external sources can vary;
use captured/replayed tool results to test deterministic logic separately.

Record outcome, acceptance evidence, model calls and tokens, tool calls by
kind, repeated outputs, distinct relevant evidence, time to first justified
action, failed calls, advisory timestamps, final stop reason and any
unintended changes. Evaluate correctness and completion before efficiency.
A shorter failed turn is not an improvement. No such controlled causal
comparison is claimed by this chapter.

See also :doc:`/reasoning/implementation`, :doc:`/harness/internals`,
:doc:`/using/context_selection` and :doc:`/using/supervision`.
