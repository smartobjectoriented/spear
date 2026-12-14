.. _uml_classes_core:

===============================
Classes: coding core and models
===============================

Three functional blocks: the Coding Core (``agent/``, with its nested
``agent/integration/`` runtime adapter and the copied ``agent/hermes/`` code),
the Model Backend (``models/``) and Completion / Finalization
(``completion/``). Headers are under ``src/include/client/<package>/``, the
code under ``src/client/<package>/``. Classes of other packages appear as
name-only boxes in a separate white frame. For the behaviour behind these
classes see :ref:`implementation_mode`, :ref:`backends` and
:ref:`evidence_verdicts`.

.. _uml_classes_core_agent_loop:

Coding Core: the loop and its host
----------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-agent-loop.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-agent-loop.svg

.. rst-class:: center

*The coding core's loop, the Host it runs against, and what one tool call leaves behind*

``loop_run()`` (``agent/loop.h``) is a free function driven by a
``loop_run_opts`` value: the model is a callback returning a ``RawTurn``, so
the core does not depend on a backend class. ``Host`` (``agent/host.h``) is
the only door to the outside: its public operations are non-virtual and call
the protected ``*_hook`` methods, a template method that lets the base class
apply common checks while ``SpearHost`` (``harness/``) or a test fake supplies
the policy. Every call ends as a ``ToolRecord``, the source for evidence,
training and replay; ``CoreResult`` aggregates them. Tool handlers are
``dispatch_handler`` entries in a table (``agent/dispatch.h``), looked up by
tool name.

.. _uml_classes_core_agent_guardrails:

Coding Core: tool-call guardrails
---------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-agent-guardrails.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-agent-guardrails.svg

.. rst-class:: center

*The Hermes tool-call guardrails used by the loop*

``loop_run()`` builds one ``ToolCallGuardrailController``
(``agent/hermes/tool_guardrails.h``) per run and asks it ``before_call()``
and ``after_call()`` around each dispatch. The controller counts identical
failing calls by ``ToolCallSignature`` (tool name plus argument hash) and
answers with a ``ToolGuardrailDecision`` whose ``action`` allows, warns,
blocks or halts. Thresholds and caps come from ``ToolCallGuardrailConfig``
and its ``LoopCapConfig``; an ``IdenticalCallObservation`` replaces a repeated
identical result with a short stub.

.. _uml_classes_core_agent_tools:

Coding Core: tool helpers, edits and prompts
--------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-agent-tools.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-agent-tools.svg

.. rst-class:: center

*Value structs of the tool, patch and prompt modules*

The tool, patch-guard and prompt modules (``agent/tools.h``,
``agent/patch_guard.h``, ``agent/prompt.h``, ``agent/hermes/fuzzy_match.h``)
are free functions; the diagram shows their option and result structs and,
in notes, the functions that use them. Notice that edits go through
``patch_guard_find_and_replace()`` before the fuzzy matcher, so a unified diff
is only ever patched by exact match.

.. _uml_classes_core_agent_runtime:

Coding Core: runtime adapter
----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-agent-runtime.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-agent-runtime.svg

.. rst-class:: center

*AgentRuntime, the AgentContext it runs and the AgentResult it returns*

``AgentRuntime`` (``agent/integration/agent_runtime.h``) is stateless: all
task state lives in ``AgentContext`` (``agent/integration/agent_context.h``),
which has about a hundred fields; only those that carry the design are shown.
The context holds the ``ModelBackend``, the ``Finalization`` state and the
coding core's ``Verdict``, and builds the coding ``Host`` through its
``coding_host`` callback. The enum ``runtime_terminal_reason`` records why a
run ended and drives the result and its repair path. ``RuntimeObserver``
decouples progress display from the runtime: ``NullRuntimeObserver`` is the
silent default, ``CliRuntimeObserver`` (``cli/``) the terminal one.

.. _uml_classes_core_agent_roles:

Coding Core: agent roles
------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-agent-roles.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-agent-roles.svg

.. rst-class:: center

*Role specifications for main, explorer, reviewer and planning agents*

``AgentRoleSpec`` (``agent/integration/agent_roles.h``) bounds a sub-agent by
role: allowed tools, turn and tool budgets, and capability flags.
The factories ``agent_roles_explorer_role()``,
``agent_roles_reviewer_role()`` and ``agent_roles_planning_role()`` take their
own option structs and return read-only specs; ``validate_registry()`` checks
the allowed tools against the ``ToolRegistry``.

.. _uml_classes_core_models_messages:

Model Backend: messages and turns
---------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-models-messages.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-models-messages.svg

.. rst-class:: center

*Provider-neutral conversation messages, tool definitions and model turns*

The provider-neutral transcript (``models/model_backend.h``) is a list of
``ConversationMessage`` objects, each made of ``ContentBlock`` subclasses
tagged by ``content_block_kind``; ``ContentBlock`` has no virtual methods, the
tag selects the subclass. A backend answers with a ``ModelTurn`` whose
``stop_reason`` drives the runtime: tool use, end of turn, truncation or
refusal. ``RawTurn`` is the lower-level, OpenAI-shaped answer the coding core's
loop consumes.

.. _uml_classes_core_models_backends:

Model Backend: backends and thinking settings
---------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-models-backends.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-models-backends.svg

.. rst-class:: center

*ModelBackend and its OpenAI-compatible and Anthropic implementations*

``ModelBackend`` has two entry points: ``complete()`` on the neutral
transcript, used by ``AgentRuntime``, compaction and planning, and ``complete_messages()`` on raw
messages, used by the coding core. ``OpenaiCompatibleBackend`` and
``AnthropicBackend`` each wrap a client; the session replay backends of
``state/`` subclass it too. ``ThinkingPolicy`` (``models/thinking.h``) turns a
thinking profile and budget into request fields. Settings reach the backends
through the ``*_opts`` structs.

.. _uml_classes_core_models_clients:

Model Backend: HTTP clients
---------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-models-clients.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-models-clients.svg

.. rst-class:: center

*The OpenAI and Anthropic clients, their transports and credentials*

``OpenaiClient`` (``models/openai_client.h``) and ``AnthropicClient``
(``models/anthropic_client.h``) own their retry policy and delegate I/O to an
abstract transport, so tests can script one. The HTTP transports,
``OpenaiHttpTransport`` and ``AnthropicHttpTransport``, are declared in the
``.cpp`` files and shown without members. ``AnthropicCredentials`` selects,
by ``credentials_kind``, a static token or a profile whose
``anthropic_access_token`` is cached and refreshed.

.. _uml_classes_core_models_service:

Model Backend: inference service control
----------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-models-service.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-models-service.svg

.. rst-class:: center

*Controllers of the managed inference service on the GPU host*

``InferenceServiceController`` (``models/inference_service.h``) stops and
restarts ``llama-server`` on the inference host, for instance to free the GPU
for training. ``SshInferenceServiceController`` does it over SSH with the
training launcher's runner; ``FakeInferenceServiceController`` is the test
double. ``gpu_workload_owner`` tells whether the GPU is free, used by the
managed service or by another workload; the training hand-off
(``training/``) reads it before it takes the GPU.

.. _uml_classes_core_models_readiness:

Model Backend: remote readiness
-------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-models-readiness.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-models-readiness.svg

.. rst-class:: center

*Readiness probes of the remote training host and the local doctor report*

``SshRemoteProbe`` (``models/remote_readiness.h``) first classifies SSH access
as an ``ssh_diagnosis``, then inspects the ``RemoteTrainingEnvironment`` and
returns a ``RemoteReadinessReport``. Reports carry the text of a
``remote_readiness_state`` and are cached in the ``TrainingStore``;
``LocalDoctorReport`` is the local counterpart built by
``remote_readiness_local_doctor()``. See :ref:`inference_host`.

.. _uml_classes_core_completion_verdict:

Completion: Verdict
-------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-completion-verdict.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-completion-verdict.svg

.. rst-class:: center

*The implementation verdict and the evidence it is decided from*

``Verdict`` (``completion/verdict.h``) is mostly static functions:
``decide()`` reads the log of ``ToolRecord`` entries and returns a verdict
whose ``state`` is ``VERDICT_PASSED``, ``VERDICT_FAILED`` or
``VERDICT_NOT_RUN``. Along the way ``evidence()`` canonicalises each record as
``VerdictEvidence`` (with the ``verdict_write_target`` entries it wrote),
``timeline()`` orders the ``Check`` runs against source edits by epoch, and
``project_evidence()`` turns the project's declared commands into
``ProjectValidationEvidence``. Notice that a check only counts when it ran
after the last change it could validate.

.. _uml_classes_core_completion_finalization:

Completion: Finalization and answer repair
------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_core-completion-finalization.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_core-completion-finalization.svg

.. rst-class:: center

*The finalization state of a run and the result it builds*

``Finalization`` (``completion/agent_finalization.h``) is a small state
machine held by the ``AgentContext``: ``AgentRuntime`` enters the finalizing
state when a budget runs out and demands a conclusion, with a bounded number
of retries. ``mixin_result()`` builds the ``AgentResult`` from the terminal
reason, the transcript and the tool log. Answer repair
(``completion/answer_repair.h``) declares no class: its free functions re-ask
the model once against the ``NormativeEvidence`` and grade the repaired
answer.

Classes shown without members: ``NullRuntimeObserver`` (it only overrides
``RuntimeObserver``), and the HTTP transports ``OpenaiHttpTransport`` and
``AnthropicHttpTransport`` (declared in ``.cpp`` files).
