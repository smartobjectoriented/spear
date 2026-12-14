.. _uml_states:

=====================
States and activities
=====================

The lifecycles the code actually implements, each named after the enum or
constants that hold its states, and two activity diagrams for the multi-step
procedures: building and publishing an image, and the bound-session change
workflow. A state or a transition that is not in the code is not drawn.

.. _uml_state_knowledge_record:

A workspace knowledge record
----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/states-knowledge-record.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/states-knowledge-record.svg

.. rst-class:: center

*enum lifecycle of a knowledge record (PROPOSED, ACTIVE, STALE, REVOKED)*

The states are ``enum lifecycle`` of
``src/include/client/state/workspace_knowledge.h``. The transitions are the
methods of ``KnowledgeStore`` in ``src/client/state/workspace_knowledge.cpp``.
Provenance decides where a record starts. A record confirmed by the user, or
backed by a file digest, is ``ACTIVE`` at once. Anything else, a model's
observation included, waits as ``PROPOSED`` until ``accept()``. ``validate()``,
run before each turn's selection, turns a record ``STALE`` when a file it
rests on changed or disappeared. Only ``ACTIVE`` records reach a turn. See
:ref:`knowledge`.

.. _uml_state_task_turn:

A task (one turn) in the Task Controller
----------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/states-task-turn.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/states-task-turn.svg

.. rst-class:: center

*TaskController::run() and its terminal enum task_status*

The final states are ``enum task_status`` of
``src/include/client/task/task_controller.h``. The intermediate states group
the steps of ``TaskController::run()`` (``src/client/task/task_controller.cpp``).
Interruption, an exhausted budget and a failure end the task straight after the
runtime returns, before any completion check. ``BLOCKED`` is a deferred
completion, not an error. A MIXED request leaves this machine for
``MixedOrchestrator::run()``, which builds its own ``TaskResult``
(:ref:`mixed_mode`).

.. _uml_state_supervised_item:

An item of a supervised session
-------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/states-supervised-item.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/states-supervised-item.svg

.. rst-class:: center

*Item states of the local supervisor (LOCAL_SUPERVISOR_ITEM_\*)*

The states are the ``LOCAL_SUPERVISOR_ITEM_*`` constants of
``src/include/client/supervisor/local_supervisor.h``, written by
``transition()`` in ``src/client/supervisor/local_supervisor.cpp``.
``intent`` is persisted before the message is sent, so a crash between the two
cannot resend it. On restart such an item parks the whole controller in
``blocked`` (``LOCAL_SUPERVISOR_STOP_UNRECONCILABLE``) rather than guess. A
failed review may send the item back to ``ready`` with a corrective
instruction (``repair_attempt()``) until the repair budget is spent. See
:ref:`local_supervisor`.

.. _uml_state_tool_call:

The outcome of a routed tool call
---------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/states-tool-call.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/states-tool-call.svg

.. rst-class:: center

*ToolRouter::execute() and its enum tool_result_status*

The final states are ``enum tool_result_status`` of
``src/include/client/harness/tool_router.h``. ``policy_gate()``
(``src/client/harness/tool_router.cpp``) refuses before any handler runs; the
refusals become envelopes through ``early_failure()``. A repeated identical
action is suppressed as ``DENIED`` too. A handler's text is classified by
``normalize_handler_result()`` from its prefix and exit code, so ``CACHED``
(an action already executed) counts as a success. See :ref:`tool_harness`.

.. _uml_state_vector_collection:

A vector collection being built
-------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/states-vector-collection.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/states-vector-collection.svg

.. rst-class:: center

*The staged <name>__building collection and its commit to the live name*

The staging name is ``<name>`` plus ``EMBEDDING_STAGING_SUFFIX``
(``"__building"``, ``src/include/client/retrieval/embedding.h``).
``embedding_staged_collection()`` and ``embedding_commit_staged()``
(``src/client/retrieval/embedding.cpp``) bracket every build of
``src/client/retrieval/index_dir.cpp``. A search keeps reading the previous
live collection until the rename. A failed build leaves only the staging
collection behind, and the next build deletes it before starting again. See
:ref:`vector-store`.

.. _uml_activity_image_build:

The image build pipeline
------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/states-image-build.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/states-image-build.svg

.. rst-class:: center

*build-tiered.sh tiers (harness, base, project, code) and spear-image publish with push.sh*

``scripts/docker/build-tiered.sh`` builds each tier as a content image,
``<tag>-content``. ``lay_code()`` then lays the harness code on it with
``docker/Dockerfile.code``, so a new harness replaces one small layer, not
the content. The ``spear.content`` label keeps the launcher's index volume
across code updates. The base derives from the harness runtime
(``Dockerfile.base``), a project from the base's content image
(``Dockerfile.project``). ``spear-image publish`` (``scripts/spear-image``) is
a code-only rebuild followed by ``scripts/docker/push.sh``. That script
decides from the image's labels, not its tag: a private image goes only to
its entity's registry unless ``--allow-push`` is given. See
:ref:`image-profiles`.

.. _uml_activity_change_workflow:

The bound-session change workflow
---------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/states-change-workflow.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/states-change-workflow.svg

.. rst-class:: center

*WorkPhaseLedger phases (enum phase) of a change asked for in a bound session*

The phases are ``enum phase`` of ``src/include/client/task/work_phase.h``,
moved only by ``WorkPhaseLedger`` (``src/client/task/work_phase.cpp``) on
recorded events. Both sides of the gap must be read (``open_plan()``) before
``PLAN``. An accepted plan item opens the write gate for the file it names
(``may_write()``), and a recorded validation result moves ``EDIT`` to
``TEST``. A validation that fails the same way twice reopens ``PLAN``
(``invalidate()``, called from ``agent_runtime.cpp``). Finalization in
``agent_finalization.cpp`` always ends in ``DONE``, after the requirement
matrix is appended. See :ref:`workflow`.
