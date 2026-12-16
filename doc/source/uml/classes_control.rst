.. _uml_classes_control:

======================
Classes: control plane
======================

The control plane is the part of the client that receives a request and
drives it to an end: the interactive CLI (``spear-chat``), the Task
Controller with Request Classification, the Session Bridge, the Local
Supervisor and the Runtime Services they share. This page gives the classes
and structs declared in their headers (``src/include/client/<package>/``),
one section per package. The functional blocks are those of
:ref:`architecture`.

Every class or struct declared in these five packages appears in at least
one diagram below. A class drawn as a name-only box inside a frame of
another package is a dependency on that package. Members are a selection:
the fields and operations that carry the design. Option structs
(``*_opts``) are drawn with a dashed ``configures`` arrow to the class whose
``create()`` takes them. Much of the CLI and of the classification code is
free functions rather than classes; where those functions are the design, a
header is drawn as a box marked ``H`` and stereotyped ``header``, listing
some of its functions. Opaque structs declared only by name
(``spinner_state``, ``cancellation_state``, ``spear_process_child``,
``chatgpt_bridge_handler``, ``runtime_observer_activity``) are not drawn.

CLI: session entry
------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-cli-entry.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-cli-entry.svg

.. rst-class:: center

*spear-chat entry point, conversation lock and settings structs*

``chat_main()`` in ``src/client/spear-chat/chat.cpp`` is the ``spear-chat``
loop. It holds a ``ConversationLock`` (``conversation_sessions.h``) so that
two terminals cannot write the same history, and for each turn builds a
``TaskRequest`` and calls ``TaskController::run()``. It is not a class.
Settings, backend selection, machine configuration and fine-tuning commands
are modules of free functions; backend selection and machine configuration
are the ``spear-chat setup`` commands (``src/client/cli/``), drawn in their
frame. The structs shown are what they pass around:
``chat_settings_env_option`` and ``chat_settings_env_switch`` describe the
command-line flags that map to environment variables,
``backend_select_choose_result`` records the backend the operator chose, and
``FinetuneCommand`` holds a parsed ``/finetune`` command.

CLI: terminal and liveness
--------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-cli-terminal.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-cli-terminal.svg

.. rst-class:: center

*Terminal output, operator prompt, interrupts and the liveness watchdog*

``src/include/client/cli/terminal_ui.h`` is the terminal side of a turn.
``CliRuntimeObserver`` implements the agent's ``RuntimeObserver`` interface,
so the runtime can report model activity and notices without knowing about
the terminal. ``Liveness`` keeps a stack of ``liveness_step`` records, one
per harness step in progress. ``Liveness::watchdog()`` returns a
``liveness_watchdog_result`` whose ``liveness_watchdog_kind`` says whether a
step went past its deadline (``OVERRUN``) or the turn has been quiet for too
long (``SILENT``). It can also cancel the turn through a
``CancellationSource``. ``TerminalUiInterruptible`` turns Ctrl-C into a
cancellation of the same kind, with a watcher thread.

CLI: corpora and knowledge
--------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-cli-corpus.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-cli-corpus.svg

.. rst-class:: center

*Corpus indexes over the vector store, and corpus and knowledge records*

``LayeredIndex`` (``corpus_search.h``) layers the operator's own
``VectorStore`` over the shipped stores, and ``CorpusSearchCorpus`` binds
one ``VectorCollection`` to the path prefix it indexes. ``CorpusIndex``
(``corpus_mcp.h``) is the index that the corpus MCP server queries.
``corpus_registry_component``, ``knowledge_commands_library_skill`` and
``claude_export_session_file`` (of ``spear-chat claude``) are plain records
returned by the corpus registry, the skill library and the export of a
session. They are not linked
to the other classes in the diagram.

CLI: turn context and tool routing
----------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-cli-turn.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-cli-turn.svg

.. rst-class:: center

*Parameter structs of context selection, tool routing and command execution*

These structs are the parameter blocks of the CLI's free functions.
``turn_context_select_turn_context()`` turns
``turn_context_select_turn_context_opts`` into the
``WorkspaceContext`` and rendered selections of the turn (see
:ref:`context_selection`). ``tool_routing_route_tool_envelope()``
(``tool_routing.h``), ``tool_handlers_classified_handler_result()``
(``tool_handlers.h``) and ``session_workspace_run_cmd_result()``
(``session_workspace.h``) produce the harness result types. The diagram
shows that the CLI passes the ``CancellationToken``, the ``AgentContext`` and
the ``execution_mode`` down to the harness, and does not hold them itself.

Task Controller
---------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-task-controller.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-task-controller.svg

.. rst-class:: center

*TaskController, its request and result, and the policies it is configured with*

``TaskController`` (``src/client/task/task_controller.cpp``) runs one
request on the ``AgentRuntime``. The runtime, the ``ToolRegistry`` and a
tool executor are given to ``create()``. Every optional collaborator comes
through ``task_controller_opts``: function pointers for child sessions,
verification, the diff provider, and the planning, exploration, review and
review-repair policies of the Runtime Services. ``TaskRequest`` has a set of
``enable_*`` flags that turn exploration, review, planning and compaction on
or off for one request. ``TaskResult`` collects what came out of the run: the
``WorkingState``, the ``AgentResult``, the verification, review and
exploration reports. Its ``task_status`` is one of
``COMPLETED``, ``FAILED``, ``INTERRUPTED``, ``BLOCKED`` or
``BUDGET_EXHAUSTED``.

Working state
-------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-task-working-state.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-task-working-state.svg

.. rst-class:: center

*The event-sourced WorkingState and the records it derives*

``WorkingState`` (``working_state.h``) is event-sourced. A ``StateEvent``
(31 ``state_event_type`` values, each tagged with a ``state_source``) is
applied with ``apply()``, and every record is derived from those events:
plan steps and revisions, discoveries, decisions, actions, failures,
verifications and reviews. ``replay_state()`` rebuilds a state from its
events. ``mutation_generation`` counts the edits, and a
``VerificationRecord`` or ``ReviewRecord`` is only current for the
generation it was made for. ``terminal_status`` is the state's own view of
how the task ended.

Work phases
-----------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-task-work-phase.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-task-work-phase.svg

.. rst-class:: center

*WorkPhaseLedger: phases, evidence, the gap plan and write decisions*

``WorkPhaseLedger`` (``work_phase.h``) moves a write request through the
phases ``INVESTIGATE``, ``PLAN``, ``EDIT``, ``TEST``, ``REVIEW`` and
``DONE``. ``EvidenceState`` records what authority (requirements) and which
implementation files have been read. ``record_plan()`` checks each proposed
``GapItem`` and returns a ``PlanAcceptance`` with an ``ItemVerdict`` for
each. Before every write the ledger answers ``may_write()`` with a
``WriteDecision``. A ``Replan`` records why an earlier plan was invalidated.
When a standard is bound, the requirements come from the normative
``RequirementSet``.

Task contracts
--------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-task-contract.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-task-contract.svg

.. rst-class:: center

*Declared task contracts and the runner that executes their checks*

A ``TaskContractDeclaration`` (``task_contract_runner.h``) lists
``DeclaredCheck`` commands and converts to the evidence package's
``TaskContract``. ``ContractRunner`` runs the checks, caching the results by
tree generation and source epoch, and evaluates them into a
``ContractEvaluation``. Each check yields a ``CheckRun`` that is either
``COMPLETED`` (with an exit code) or ``BLOCKED`` (with a reason).
``ContractIntegration`` (``task_contract_integration.h``) attaches a
declaration to an ``AgentContext``. The free functions of the same header
let the contract suppress generic checks and block completion. The free
functions of ``work_order.h`` read an operator's work order from the
conversation. They have no class and are not drawn.

Request Classification
----------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-task-classification.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-task-classification.svg

.. rst-class:: center

*Request Classification: answer scope, write intent and request scope*

``src/include/client/task/classification/`` decides, per turn, what a
request is about and whether it asks for a change. ``answer_scope_of()``
gives one of the request classes of :ref:`request_classes`. These are the
string constants ``ANSWER_SCOPE_GENERAL``, ``ANSWER_SCOPE_IMPLEMENTATION``,
``ANSWER_SCOPE_NORMATIVE`` and ``ANSWER_SCOPE_MIXED``, not an enum, and the
same header decides which history and tools the turn keeps.
``request_intent.h`` sets the write intent: the result is a write when the
pattern says so OR the model's one-word ``WRITE``/``ASK`` judgment does. The
judgment is charged to a ``BudgetManager``. ``RequestScope`` is the only
class in the package. It holds the roots, anchors and designated or
prohibited paths of a request, and gives the refusals for writes and shell
commands that fall outside them.

Session Bridge: sessions
------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-bridge-sessions.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-bridge-sessions.svg

.. rst-class:: center

*The ChatGPT Session Bridge and the spear sessions it drives*

``Bridge`` (``chatgpt_bridge.h``) is the MCP tool surface of
:ref:`bridge`. Each tool (``start_session``, ``send``, ``wait``,
``interrupt``, ``transcript``, ``supervisor_start``, …) is a static
function, and ``call()`` dispatches to it by name. The bridge owns one
``SpearProcess`` per session, which is a real ``spear-chat`` child with a
reader thread. The process tracks its turns with a ``TurnTracker`` and reads
how each turn ended from the ``TurnRecording`` file through a
``turn_recording_cursor``. ``AuditReader`` serves the recorded audit and
tool results. ``Reply`` is the HTTP answer of ``chatgpt_bridge_respond()``.
``chatgpt_bridge_options`` holds the parsed command line of
``chatgpt_bridge_main()``.

Session Bridge: events and webhooks
-----------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-bridge-events.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-bridge-events.svg

.. rst-class:: center

*Event subscriptions and signed webhook delivery*

``EventService`` (``bridge_subscriptions.h``) handles subscriptions to turn
events. Events reach it through the bridge's event sink: each one a
``TurnTracker`` emits is passed to ``publish()``. Delivery is scheduled on a
``Dispatcher`` (``bridge_webhooks.h``), a worker pool with a timed heap; retries
follow the service's backoff. Each delivery is posted by ``BridgeWebhooksTransport``, whose
virtual ``post()`` lets tests replace the network. A callback URL is parsed
into a ``bridge_webhooks_url`` and checked against the allowed hosts before
anything is sent.

Session Bridge: watch client
----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-bridge-watch.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-bridge-watch.svg

.. rst-class:: center

*The bridge client and the session follower of bridge-watch*

``Client`` (``bridge_watch.h``) is the client side of the bridge: it calls
one MCP tool by name. ``Follower`` polls a session through it and prints its
progress, keeping a queue of ``follower_message`` items not yet shown.
``bridge_watch_watch()`` runs that loop with the timing of
``bridge_watch_watch_opts``. The Local Supervisor reuses the same
``Client``.

Local Supervisor
----------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-supervisor.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-supervisor.svg

.. rst-class:: center

*Supervisor, its journal, the baseline and evidence of each dispatched step*

``Supervisor`` (``src/client/supervisor/local_supervisor.cpp``) runs a
finite plan over a bridge session, as described in
:ref:`local_supervisor`. Before each message is sent,
``local_supervisor_capture_baseline()`` records a ``Baseline``. Afterwards,
``local_supervisor_collect_evidence()`` gathers the
``LocalSupervisorEvidence`` of the turn: console, tool calls, outcome.
``Reviewer`` gives the verdict on that evidence. ``Journal``
(``local_supervisor_store.h``) persists the state and an event journal
under a lock, so a run can resume. ``WorkerLease`` makes sure only one
worker drives a given bridge URL and session. ``local_supervisor_main()``
takes it, not the ``Supervisor`` class, so it has no link in the diagram.
``BridgeClient`` wraps a ``Client``.

Local Supervisor: reviewers and repairers
-----------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-supervisor-review.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-supervisor-review.svg

.. rst-class:: center

*Reviewer and repairer factories and the function types they produce*

``local_supervisor_review.h`` produces the two function types the
supervisor calls. A reviewer is a ``local_supervisor_review_evaluate_fn`` and
a repairer is a ``local_supervisor_review_repair_fn``. Each comes either from
a local OpenAI-compatible endpoint (``model_reviewer``, ``local_repairer``)
or from OpenAI (``openai_reviewer``, ``openai_repairer``), configured by the
corresponding options struct. All of them send a
``local_supervisor_review_request`` through an injectable
``local_supervisor_review_opener_fn``. The function types are drawn as
classes stereotyped ``typedef``.

Runtime Services: budgets and failures
--------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-runtime-budgets-failures.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-runtime-budgets-failures.svg

.. rst-class:: center

*Budget accounting and the retry policy for classified failures*

``BudgetManager`` (``budgets.h``) counts consumption per ``budget_kind``
against a ``BudgetLimit``. ``allocate_child()`` gives a child agent its own
manager, and that manager's consumption is also charged to its parent.
``RetryPolicy`` (``failure_policy.h``) maps a ``Failure`` to a
``RetryDecision``. The ``failure_kind`` (16 values) decides whether the
``retry_action`` is ``RETRY``, ``REPROMPT``, ``DO_NOT_RETRY`` or
``TERMINATE``.

Runtime Services: cancellation and hooks
----------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-runtime-cancellation-hooks.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-runtime-cancellation-hooks.svg

.. rst-class:: center

*Cancellation sources and tokens, and tool lifecycle hooks*

A ``CancellationSource`` (``cancellation.h``) cancels the
``CancellationToken`` it owns, at a ``cancellation_scope`` of
``OPERATION`` or ``TASK``. A ``LinkedCancellationToken`` embeds a token
that is cancelled when either its parent or its local token is.
``HookManager`` (``hooks.h``) passes each ``ToolHookEvent`` to the
registered ``ToolLifecycleHook`` objects, before a tool runs, after it runs
and when it fails. It records failures of the hooks themselves and does not
let them propagate.

Runtime Services: delegation
----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-runtime-delegation.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-runtime-delegation.svg

.. rst-class:: center

*Delegation of a sub-task to a trusted agent role*

``DelegationManager`` (``orchestration.h``) delegates a
``DelegationRequest`` to the handler registered for its ``agent_role``. The
role is resolved by the ``TrustedRoleRegistry``. The request carries its own
turn, tool and context budgets, and says whether the child may delegate in
turn. The ``DelegationResult`` reports a ``delegation_status`` and the
``DelegationUsage`` that was consumed.

Runtime Services: exploration
-----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-runtime-exploration.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-runtime-exploration.svg

.. rst-class:: center

*Read-only exploration by a child session*

``ExplorationPolicy`` decides whether a task needs exploration first.
``ExplorationService`` then runs an ``ExplorationRequest`` in a child
session of the explorer role (see :ref:`exploration`), within a
``BudgetManager``, and returns an ``ExplorationReport``. ``ingest()`` puts
the report into the parent's ``AgentContext`` as a ``ContextItem``. The
active child can be cancelled through ``cancel_active()``.

Runtime Services: planning
--------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-runtime-planning.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-runtime-planning.svg

.. rst-class:: center

*Planning policy and the plan steps it writes into the working state*

``PlanningPolicy`` (``planning.h``) decides whether to plan.
``PlanningService::create()`` asks the model for at most a given number of
``PlanStepDefinition`` items. Its static operations apply, start, complete,
revise and advance steps in the working state of the ``AgentContext``,
using the task package's ``plan_step_status``.

Runtime Services: review
------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-runtime-review.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-runtime-review.svg

.. rst-class:: center

*Independent review of a change and the policies that gate completion*

``ReviewService`` (``reviewer.h``) gives a ``ReviewRequest`` to a reviewer
child session. The request is built around the ``DiffEvidence`` of one
``mutation_generation``. The ``ReviewResult`` has a ``review_verdict``
(``ACCEPT``, ``REPAIR_REQUIRED`` or ``BLOCKED``) and blocking and
non-blocking ``ReviewFinding`` items, each with a severity and one of 11
categories. Two policies sit around the service. ``ReviewPolicy`` decides
whether to review and whether completion is allowed, given the working state
and the ``CompletionEvaluation``. ``ReviewRepairPolicy`` limits the number
of repair cycles.

Runtime Services: compaction
----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_control-runtime-compaction.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_control-runtime-compaction.svg

.. rst-class:: center

*Context compaction: policy, artifact, structured state and summarizers*

``CompactionService`` (``compaction.h``) compacts a ``CompactionRequest``
when ``CompactionPolicy::triggered()`` says the context is under pressure,
or when the operator asks (``compaction_mode``). It produces a
``CompactionArtifact``, which pairs a ``StructuredCompactionState`` with a
narrative ``ConversationSummary``. The structured state is projected from
the ``WorkingState``, and ``compaction_validate_compaction()`` checks a
candidate against that projection. The narrative comes from a
``ConversationSummarizer``: ``ExtractiveSummarizer`` is deterministic, and
``ModelBackendSummarizer`` asks a model, charged to a budget. The
``compact_plan_step``, ``compact_action``, ``compact_failure``,
``compact_verification`` and ``evidence_reference`` structs are drawn
without members. They are reduced copies of the working-state records.
