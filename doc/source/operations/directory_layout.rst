.. _directory_layout:

================
Directory layout
================

The code lives in the checkout — ``~/spearka`` in the examples; the tree can sit
anywhere.  Three directories outside it matter as well: the configuration
directory (`Configuration`_) and the state directory (`Persistent state`_),
both per user, and, on an inference host, the runtime root that
``scripts/bootstrap-runtime.sh`` populates (``~/spearka-runtime`` in the
examples, :doc:`/model/runtime_bootstrap`).  The checkout itself holds
application code, its content and, when a model is served locally,
multi-gigabyte model weights, so it is worth knowing which is which before
running a ``find`` over it.

.. figure:: /img/SPEARKA-Layout.svg
   :width: 100%
   :alt: SPEARKA checkout directory layout

   The checkout at a glance: application, models, state.

Top level
=========

.. list-table::
   :header-rows: 1
   :widths: 26 74

   * - Path
     - Content
   * - ``src/``
     - All the source code: ``src/client/`` (one directory per functional
       block of the application), ``src/server/`` (the SPEARKA Server's
       programs), ``src/common/`` (the library both link), ``src/tools/``
       (build and documentation tools) and ``src/include/``, which holds
       every header under the same tree (``src/include/client/cli/…``).
       Each program is one directory named after it, beside the blocks of
       its component: ``main()`` ends the program's principal file, such
       as ``src/client/spearka-chat/chat.cpp``.
   * - ``bin/``
     - The programs as the build leaves them: ``spearka-chat`` and
       ``spearka-network-watch`` (client),
       ``spearka-embed-server`` (server) and ``spearka-tools``.  Not tracked.
   * - ``client/``
     - Tracked content only: the launcher ``spearka-chat.sh``, the data files
       the programs read at run time (``agent/tool_schemas.json``,
       ``eval/``, ``tool-guide.md``), the harness's knowledge layer
       ``knowledge/`` (:ref:`knowledge_layers`), ``deploy/`` and the
       templates of the configuration files (``local.conf.template``,
       ``*.example``).  No code, and
       nothing is written there: the machine's configuration and its state
       live in the per-user directories below.
   * - ``server/``
     - The SPEARKA Server's configuration, scripts and runtime manifest (see
       `The server component`_).
   * - ``scripts/``
     - Release, configuration and image scripts (``spearka-configure``,
       ``spearka-image``, ``spearka-consolidate``, ``spearkaversion.sh``,
       ``refresh-musl-headers.sh``) and the
       inference host's ``bootstrap-runtime.sh``.  ``scripts/docker/`` builds
       the image (``build.sh``, ``push.sh`` and the staging helpers) and runs
       it (``spearka-docker.sh``).
   * - ``docker/``
     - The container image: ``Dockerfile``, the entrypoint and the
       relative-path corpus registry.  It sits at the root rather than under
       ``client/`` because it draws on both (:doc:`/start/container`).
   * - ``spearka-chrome/``
     - SPEARKA Chrome: the extension through which SPEARKA drives the user's
       Chrome, its pairing host and the Playwright build adaptations; the
       image ships what it builds from them.  ``src/client/browser/playwright/``
       is the pinned upstream source.
   * - ``build/``
     - The CMake build tree (``make``) and the test programs.  Not tracked.
   * - ``CMakeLists.txt``, ``Makefile``, ``cmake/``
     - The build: ``make`` is a thin front end to CMake
       (:ref:`installation`).
   * - ``models/``
     - Model weights, when a model is served locally.  Not tracked.
   * - ``llama.cpp-next/``
     - The ``llama.cpp`` checkout and build providing ``llama-server``, when
       built locally.  Not tracked.
   * - ``env.sh``
     - ``. ./env.sh`` from the tree's root puts ``scripts/`` on ``PATH``
       (``spearka-configure``, ``spearka-image``).
   * - ``doc/``
     - This documentation (:doc:`/contributing/documentation`).
   * - ``.github/workflows/docs.yml``
     - The only CI workflow: it builds this documentation and publishes it.

The application
===============

Every functional block in the source architecture has a corresponding
directory under ``src/client/``, and its headers sit in the same place under
``src/include/client/``.  Include paths are rooted at ``src/include``
(``#include <client/retrieval/embedding.h>``). The following table is the
implemented layout, not a proposed package structure.

The client is one program, ``spearka-chat``, in ``src/client/spearka-chat/``.
Run without a command word, it starts the chat; a first word names a command
group (``spearka-chat corpus add``, ``spearka-chat setup consolidate``) whose
entries live in the blocks: ``cli/`` for ``corpus``, ``setup`` and
``claude``, ``standard/``, ``supervisor/``, ``bridge/``, ``training/``, and
``eval/`` and ``benchmarks/`` for ``eval`` and ``acceptance-child``.  One
helper is a program of its own because it is copied alone onto machines
without SPEARKA: ``spearka-network-watch`` (``src/client/spearka-network-watch/``).
There is no ``main.cpp``: ``main()``
ends the program's principal file, after the tables of its commands in
``src/client/spearka-chat/chat.cpp``.  ``spearka_program(<component>)`` in
``cmake/SpearkaBlock.cmake`` builds the executable from the directory's files
and also puts them in the component's library, like those of a block, where
the tests reach them; ``main()`` is declared ``SP_PROGRAM`` (weak) so that a
test's own ``main()`` takes precedence.

Each block is C++ classes, at least one per block: ``ToolRouter`` and
``Host`` in ``harness/``, ``AgentRuntime`` in ``agent/integration/``,
``ModelBackend`` and its implementations in ``models/``, ``VectorStore`` in
``retrieval/``.  What the client and the server both need is a class of
``src/common/``, such as ``EmbedProtocol``, the wire format between the
embedding client and the worker.  :ref:`coding_conventions` says how the
classes are written.

.. list-table::
   :header-rows: 1
   :widths: 32 68

   * - Package
     - Responsibility
   * - ``cli/``
     - Interactive REPL, startup, operator commands and UI adapters.
   * - ``bridge/``
     - MCP session bridge, event delivery, subscriptions and bridge client.
   * - ``supervisor/``
     - Local plan execution, acceptance review and supervisor journal.
   * - ``task/``
     - Task controller, working state, work orders, phases and task contracts.
   * - ``task/classification/``
     - Request intent, answer scope and request classification.
   * - ``context/``
     - Context selection, rules, skills and workspace context assembly.
   * - ``agent/``
     - Coding core: loop, dispatch, prompt and host interface. The
       independent core is unchanged; ``agent/integration/`` contains its
       SPEARKA-specific runtime adapter, model turns and legacy orchestration,
       and ``agent/hermes/`` the code copied from Hermes Agent under its MIT
       licence (loop constants, guardrails, helpers). Both are part of the
       Coding Core block, not separate services.
   * - ``normative/``
     - Normative claims, constraints, coverage, predicates and provisions.
   * - ``normative/mixed/``
     - Mixed normative and implementation orchestration.
   * - ``exploration/``
     - Exploration, progress, objective review and task-focus monitoring.
       These monitors remain advisory; the experimental 03C controller
       has not been activated by this structural migration.
   * - ``learning/``
     - Causal review, trajectory learning and strategy learning.
   * - ``runtime/``
     - Shared budgets, cancellation, compaction, failure policy, hooks,
       orchestration, planning and reviewer services.
   * - ``models/``
     - Model backends, thinking policy and inference-service adapters.
   * - ``retrieval/``
     - Embeddings and corpus indexing.
   * - ``standard/``
     - Standards ingestion, structure, storage, retrieval and tools.
   * - ``harness/``
     - SpearkaHost, capability gateway, tool registry, exposure and router.
   * - ``harness/execution/``
     - Workspace, command runner, audit log and session scratch space.
   * - ``harness/web/``
     - Native Internet search and URL fetching.
   * - ``harness/mcp/``
     - External MCP capability provider.
   * - ``harness/safeguards/``
     - Authorization and command policy, mutation boundary, write protection,
       target policy, persistence checks and enforced repeat/refusal guards.
   * - ``evidence/``
     - Canonical evidence, action recording, verification and project checks.
   * - ``completion/``
     - Completion verdict, turn finalization and constrained answer repair.
   * - ``state/``
     - Session persistence, replay, results, trace and workspace knowledge.
       This is source code; the configured persistent state directory is
       separate.
   * - ``training/``
     - Offline dataset capture, curation, governance and training control.
   * - ``tests/``, ``eval/``, ``benchmarks/``
     - Validation and evaluation, outside the live architecture.
   * - ``spearka-*/``
     - One directory per program (``spearka-chat/``,
       ``spearka-network-watch/``): its principal file, ``main()`` at its
       end.
   * - ``doc/``
     - Standalone notes beside the code.

Source package tree
-------------------

The diagram at the beginning of :doc:`/overview/architecture` and the tree
below describe the same 26 functional blocks; the tree also lists the
program directories, which are not blocks. Representative entry modules
are shown beside each package; other implementation files remain in the
same package. The internal ``agent/integration/`` adapter and the copied
``agent/hermes/`` code are part of the Coding Core block, not separate
services. Every block in the architecture figures maps one-to-one to one of
these directories; the operator terminal, the spearka-chat launch and the
General Implementation Path are routes and external actors, not directory
blocks.

Block-to-directory mapping
^^^^^^^^^^^^^^^^^^^^^^^^^^

Every block and nested block of the source architecture figure, and of the
opening illustration, with its single source directory. ``spearka-tools check-docs``
checks the canonical diagram specification behind this table: every block
names one existing directory holding source files.

.. list-table::
   :header-rows: 1
   :widths: 30 34 36

   * - Diagram block
     - Source directory
     - Notes
   * - Interactive CLI
     - ``src/client/cli/``
     - what the chat runs, and the ``corpus``, ``setup`` and ``claude``
       commands; ``main()`` is in ``src/client/spearka-chat/``
   * - Session Bridge
     - ``src/client/bridge/``
     - ChatGPT bridge client
   * - Local Supervisor
     - ``src/client/supervisor/``
     - drives the same bridge
   * - Task Controller
     - ``src/client/task/``
     - routes by request class
   * - Request Classification
     - ``src/client/task/classification/``
     - nested block of ``task/``
   * - Context Selection
     - ``src/client/context/``
     -
   * - Coding Core
     - ``src/client/agent/``
     - owns the nested ``agent/integration/`` adapter and the copied
       ``agent/hermes/`` code
   * - Normative Runtime
     - ``src/client/normative/``
     -
   * - Mixed Orchestration
     - ``src/client/normative/mixed/``
     - nested block of ``normative/``
   * - Exploration
     - ``src/client/exploration/``
     - advisory monitors; distinct from ``learning/``
   * - Learning
     - ``src/client/learning/``
     - causal and trajectory guidance; distinct from ``exploration/``
   * - Runtime Services
     - ``src/client/runtime/``
     -
   * - Model Backend
     - ``src/client/models/``
     - adapters, not weights
   * - Inference Service
     - ``server/inference/``
     - SPEARKA Server side; not ``SpearkaHost``
   * - Embedding Worker
     - ``server/embed/``
     - SPEARKA Server side; not ``SpearkaHost``
   * - Retrieval / RAG
     - ``src/client/retrieval/``
     -
   * - Standards
     - ``src/client/standard/``
     -
   * - Tool Execution Host
     - ``src/client/harness/``
     - implements ``SpearkaHost``; the client-side control-policy boundary,
       not the client/server boundary
   * - Workspace & Execution
     - ``src/client/harness/execution/``
     - nested block of ``harness/``
   * - Native Web Tools
     - ``src/client/harness/web/``
     - nested block of ``harness/``
   * - External MCP
     - ``src/client/harness/mcp/``
     - nested block of ``harness/``
   * - Enforced Safeguards
     - ``src/client/harness/safeguards/``
     - nested block of ``harness/``
   * - Verification & Evidence
     - ``src/client/evidence/``
     -
   * - Completion / Finalization
     - ``src/client/completion/``
     -
   * - Persistent State
     - ``src/client/state/``
     - code, not the mounted state volume
   * - Offline Training
     - ``src/client/training/``
     - outside the live turn
   * - General Implementation Path
     - *no directory*
     - a route: ``task/classification/`` -> ``task/task_controller.cpp`` ->
       the coding core; explicitly not a block
   * - Operator terminal, spearka-chat launch, ChatGPT
     - *no directory*
     - external actors and launch path; ``client/spearka-chat.sh`` and
       ``scripts/docker/spearka``; explicitly not blocks

.. code-block:: text

   spearka/
     src/client/                     SPEARKA Client (headers: src/include/client/)
       cli/                          corpus_search.cpp, turn_context.cpp
       bridge/                       chatgpt_bridge.cpp, bridge_watch.cpp
       supervisor/                   local_supervisor.cpp
       task/                         task_controller.cpp, working_state.cpp
         classification/             answer_scope.cpp, request_intent.cpp
       context/                      context_selection.cpp, context_engine.cpp
       agent/                        loop.cpp, host.cpp, dispatch.cpp
         integration/                agent_core_turn.cpp, agent_runtime.cpp
         hermes/                     loop_constants.cpp, tool_guardrails.cpp,
                                     think.cpp, file_helpers.cpp
       normative/                    normative_constraints.cpp, normative_evidence.cpp
         mixed/                      mixed_orchestration.cpp
       exploration/                  exploration_monitor.cpp, progress_monitor.cpp,
                                     progress_review.cpp, task_scope.cpp
       learning/                     causal_review.cpp, trajectory_learning.cpp,
                                     strategy_learning.cpp
       runtime/                      budgets.cpp, cancellation.cpp, planning.cpp
       models/                       model_backend.cpp, inference_service.cpp
       retrieval/                    embedding.cpp, index_corpus.cpp, vector_store.cpp
       standard/                     standard_store.cpp, standard_retrieval.cpp
       harness/                      control_plane.cpp, tool_router.cpp
         execution/                  workspace.cpp, tool_runtime.cpp, session_scratch.cpp
         web/                        web_search.cpp, web_fetch.cpp
         mcp/                        mcp_provider.cpp
         safeguards/                 command_policy.cpp, target_policy.cpp,
                                     mutation_boundary.cpp, refusal_breaker.cpp
       evidence/                     agent_recording.cpp, agent_verification.cpp
       completion/                   verdict.cpp, agent_finalization.cpp
       state/                        session_store.cpp, tracing.cpp, workspace_knowledge.cpp
       training/                     training_controller.cpp, training_data.cpp
       spearka-chat/                   chat.cpp: the chat and its command groups
       spearka-network-watch/          network_watch.cpp
     src/server/                     SPEARKA Server (headers: src/include/server/)
       embed/                        worker.cpp
       spearka-embed-server/           embed_server.cpp
     src/common/                     sp_*.c: the common library (headers: src/include/common/)
     src/tools/                      image and documentation tools (spearka-tools/tools.cpp)
     server/inference/               serve.sh, install-llamacpp.sh

The directory ``src/client/state/`` contains C++ source files; it
must not be confused with the mounted persistent state volume (normally
``/state``). Likewise ``src/client/models/`` contains model adapters, not the
GGUF weights. The server's configuration, runtime manifest and deployment
scripts are support files, not additional reasoning components.

The Docker code layer and the source-snapshot launcher include all these
runtime packages. Existing immutable snapshots keep their original code;
a new image or the updated source launcher is required to run the migrated
layout. The migration changes module locations, not exploration policies
or authorization semantics.

Beside the packages, ``client/`` holds the launcher ``spearka-chat.sh``
(`Entry points`_), ``tool-guide.md``
(the tool usage guide handed to the model), ``LOCAL_SUPERVISOR.md`` (the local
supervisor's full account, :doc:`/using/supervision`), ``GITLAB.md``,
``GITHUB_MR.md`` and ``TRAINING_DATA.md`` (the operator's notes on the
training-data workflow, :doc:`/model/training`).

The server component
====================

.. list-table::
   :header-rows: 1
   :widths: 22 78

   * - Path
     - Content
   * - ``server/inference/``
     - ``serve.sh`` (runs ``llama-server`` from configuration),
       ``install-llamacpp.sh``, and the ``spearka-inference`` systemd unit with
       ``render-unit.sh``.
   * - ``server/config/``
     - ``server.conf.example`` and ``gpu.conf.example``: what a deployment
       must say.  The real files live under the runtime root, never here.
   * - ``server/embed/``
     - Notes on the embedding worker, whose code is
       ``src/server/embed/worker.cpp``, built with
       ``src/server/spearka-embed-server/embed_server.cpp`` as ``spearka-embed-server``:
       it answers the client's remote embedding requests from this host's
       ``/v1/embeddings`` endpoint.
   * - ``server/runtime/``
     - ``manifest.json``, what ``bootstrap-runtime.sh`` installs.
   * - ``server/scripts/``
     - ``fetch-model.sh``, which fetches a GGUF, shards included;
       ``fetch-embed-models.sh`` and ``serve-embed.sh``, which fetch the
       embedding GGUFs and serve them with ``llama-server``;
       ``build-llama.sh``.
   * - ``server/registry/``
     - ``run-registry.sh``, the private image registry workstations pull
       from.
   * - ``src/server/tests/``
     - The server's own suite; it needs no GPU (:doc:`/operations/testing`).

Configuration
=============

What the operator or a setup command chooses for this machine lives in the
*configuration directory*: ``SPEARKA_CONFIG_DIR`` when it is set and not empty,
else ``$XDG_CONFIG_HOME/spearka``, else ``~/.config/spearka``.  None of it is in
git; ``client/`` holds the template each one is usually written from
(``local.conf.template``, ``*.example``).
An image sets ``SPEARKA_CONFIG_DIR=/opt/spearka/client``, so its registry and its
``active-*.conf`` sit beside its content (:doc:`/start/container`).

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - File
     - Meaning
   * - ``local.conf``
     - THE machine configuration: the ``SPEARKA_*`` settings a deployment
       needs and nothing a clone should inherit.  ``spearka-chat.sh``, ``env.sh``
       and the image and docker scripts source it if it is there, and run on
       the defaults if it is not.  ``spearka-configure`` (``spearka-chat setup
       machine-config``) regenerates its generated top block and keeps
       everything below the local-additions marker; a file without the
       generated header (one written by ``spearka --install`` or
       ``spearka-client-setup.sh``) is kept whole below the marker.  It also
       names the remote pod of ``spearka-chat --remote`` (``POD_HOST``,
       ``POD_PORT``, ``POD_KEY``, ``POD_MODEL``; the launcher saves a new
       host and port there) and the inference host of ``--reds``
       (``REDS_HOST``, ``REDS_PORT``, ``REDS_MODEL``, ``SPEARKA_REDS_KEY``).
   * - ``projects.json``
     - The corpus registry of this machine: named workspaces the chat can
       open, mapping a short name to an absolute path and a project kind.
       The knowledge layers' ``rag/projects.json`` add the corpora it does
       not name.  ``spearka`` binds every tree it declares at its own path, and
       the file itself, read-write, as the registry a session in the
       container writes (:ref:`machine_corpora`).  Rewritten in place, never
       replaced: a running container may bind it.
   * - ``capabilities.json``
     - External capability providers registered per workspace (MCP servers
       over stdio).  ``SPEARKA_CAPABILITIES_FILE`` overrides the path.
   * - ``active-model.conf``
     - Absolute path of the GGUF that ``spearka-chat --local`` serves when it
       starts the local server; ``SPEARKA_MODEL`` in the environment overrides
       it.  An inference host chooses its model in its own ``server.conf``
       instead (:doc:`/model/model_serving`).
   * - ``active-lora.conf``
     - LoRA adapter path, or the literal ``none``; absent, no adapter.
       ``SPEARKA_LORA`` overrides.
   * - ``active-gpu.conf``
     - UUID of the GPU the local server and the embedding work are pinned
       on.
   * - ``active-embedder.conf``
     - The embedding model that indexing and retrieval use; absent, empty
       or naming an unknown model, ``BAAI/bge-m3``.  ``SPEARKA_EMBED_MODEL``
       overrides.
   * - ``active-embed-url.conf`` · ``active-embed-remote.conf`` ·
       ``active-embed-remote-cmd.conf``
     - Where embedding runs: an endpoint URL, or the host and the command
       that run the embedding worker remotely (:doc:`/using/retrieval`).
       ``SPEARKA_EMBED_URL``, ``SPEARKA_EMBED_REMOTE`` and
       ``SPEARKA_EMBED_REMOTE_CMD`` override.

The tracked content the programs read sits in ``client/``:

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Path
     - Meaning
   * - ``tool-guide.md``
     - The tool usage guide handed to the model.
   * - ``knowledge/``
     - The harness's knowledge layer (:ref:`knowledge_layers`):
       ``rules.d/`` (prompt fragments, each applied where its header scopes
       it; ``rules.d/corpora/<name>.md`` a corpus's orientation map,
       :ref:`orientation_maps`), ``skills/`` (task recipes,
       :ref:`skill_library`), ``benches/``, ``rag/`` and ``index/``.  It
       ships with only its READMEs; ``.gitignore`` keeps anything dropped
       there out of commits.

``active-backend.conf`` is state, not configuration: see `Persistent state`_.

.. _resource-directories:

Content the deployment owns
===========================

Rules, skills and benches are *content*, not code — and a deployment's own
rules, its skills and the bench that rates it are exactly the material that
does not belong in a public tree.  They live in knowledge layers of the same
layout: the harness's ``client/knowledge/``, a base's and a project's
``spearka-private/client/knowledge/`` (:ref:`knowledge_layers`).  No variable
relocates them, and none is read from the configuration directory: a
session reads its install's layer and the project layer above its
directory, and an image carries the layers it was built from.

``SPEARKA_RULES_DIR``, ``SPEARKA_SKILLS_DIR``, ``SPEARKA_BENCH_DIR``,
``SPEARKA_CONTENT_TREES`` and ``SPEARKA_PROJECT_TREES`` are no longer read.

.. _persistent-state:

Persistent state
================

What a session accumulates goes to the *state directory*:
``SPEARKA_STATE_DIR`` (``--state-dir``) when it is set and not empty, else
``$XDG_STATE_HOME/spearka``, else ``~/.local/state/spearka``.  An image sets it
to ``/opt/spearka/state``, and the container to its mounted state volume
(:doc:`/start/container`).  Pointing ``SPEARKA_STATE_DIR`` at another directory
moves everything below at once; the variables named in a row move that row
alone.

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Path
     - Content
   * - ``vector-store/``
     - The vector store (``retrieval/vector_store.cpp``, its own on-disk
       format).  ``SPEARKA_DB_PATH`` (``--db-path``) moves it; in an image,
       ``SPEARKA_SHIPPED_DB_PATH`` and ``SPEARKA_PROJECT_DB_PATH`` name the
       shipped indexes, ``knowledge/index/base`` and ``index/project`` of the
       image's application directory, read after the session's own.  Rebuildable from the
       sources it indexes.  A tree indexed before the rename keeps
       ``chromadb/``, which is still used when it holds a native store; an
       index written by the former ChromaDB implementation is not read and
       must be rebuilt (:doc:`/using/retrieval`).
   * - ``llama-server.log``
     - Log of the local ``llama-server`` that ``spearka-chat --local`` starts.
   * - ``knowledge.sqlite3``
     - Workspace knowledge (``/remember``, ``/knowledge``).
       ``SPEARKA_KNOWLEDGE_DB`` names the file.  A read-only team copy may
       sit under ``SPEARKA_COMMON_STATE_DIR`` (:ref:`knowledge`).
   * - ``standards/``
     - The normative-standard store.  ``SPEARKA_STANDARDS_ROOT`` moves it.
   * - ``audit/tool-actions.jsonl``
     - Append-only audit trail of mutating tool attempts.  Metadata only:
       assignments that look like secrets are redacted before the record is
       written.
   * - ``audit/runtime-trace.jsonl``
     - The runtime trace, written only with ``--trace``; ``--trace-file``
       (``SPEARKA_TRACE_FILE``) moves it.
   * - ``audit/sessions/`` · ``audit/tool-results/`` · ``audit/checkpoints/``
     - Resumable task snapshots, referenced large results, and pre-mutation
       rollback bytes.  Active sessions may reference the latter two.
   * - ``audit/training-data/``
     - Canonical training episodes, the source a bundle freezes from
       (:doc:`/model/training`).  ``SPEARKA_TRAINING_CAPTURE=0`` turns capture
       off.
   * - ``audit/benchmarks/<time>/``
     - The runs of the benchmark runner (``client/knowledge/benches/README.md``).
   * - ``rules-learned.md``
     - Rules taught at runtime with ``/recall``.  They apply in every
       workspace, on every turn but a normative one.
   * - ``history-adhoc-<tag>.json`` · ``history-archive.jsonl``
     - Conversation transcripts, one per corpus, and their archive.
   * - ``memories-adhoc-<tag>.md`` · ``….md.metadata.json``
     - Legacy remembered notes and their metadata.  Not shown to a turn;
       their content reaches one only once migrated into workspace knowledge.
       ``SPEARKA_MEMORIES_FILE`` names the file.
   * - ``trajectories.jsonl`` · ``experience.jsonl``
     - Rated agent trajectories and the samples ``/good`` records, kept for
       fine-tuning.  ``SPEARKA_TRAJECTORY_FILE`` and ``SPEARKA_EXPERIENCE_FILE``
       move them.
   * - ``projects/<name>/``
     - The cached result of probing a project's build and test commands.
   * - ``migrated-from-client/projects.json.<time>``
     - The registry a container session once kept here.  ``spearka`` moves
       the entries whose tree this machine has into the configuration
       directory's ``projects.json`` (saved first beside it as
       ``projects.json.bak-<time>``) and keeps the file here.
   * - ``training-execution.json``
     - The training host the operator control plane launches on; an example
       ships as ``client/training-execution.json.example``.
   * - ``ft0/``
     - The samples of the abstention evaluation
       (``client/eval/abstention/README.md``).
   * - ``active-backend.conf``
     - The backend chosen last, preselected by the startup picker.
   * - ``.input_history``
     - The prompt's line-editing history.

``<tag>`` is derived from the corpus root, so history follows the tree rather
than the directory a session was launched from.

On a checkout, ``scripts/common/spearka-bin.sh``, which the launchers source,
moves once the untracked machine files an older checkout left in ``client/``:
``local.conf`` becomes ``<config>/local.conf``, or is appended to it; a
``machine.env``, its former name, takes its place when there is none, and
otherwise only adds the settings ``local.conf`` lacks;
the other configuration files go to the configuration directory,
``client/vector-store`` to ``<state>/vector-store``, and the session state
to the state directory — or, when ``SPEARKA_STATE_DIR`` was already set, to a
backup.  What was dropped in the former ``client/rules.d``,
``client/skills`` and ``client/benches`` moves to the same place under
``client/knowledge/``.  Nothing is deleted: a file that cannot take its new place goes to
``<state>/migrated-from-client/<timestamp>/``.  A second run finds nothing to
move.  The same script provides ``spearka_config_dir`` and ``spearka_state_dir``,
the shell side of the two resolutions above.

.. _entry-points:

Entry points
============

``. ./env.sh``, from the tree's root, puts ``scripts/`` at the front of
``PATH`` and the programs of ``bin/`` at its end.  The launchers below are
linked onto ``PATH`` under their names (``spearka --install`` copies itself to
``~/.local/bin``), and the rest of this documentation uses the names.
The launcher ``spearka-chat`` and the program ``bin/spearka-chat`` it starts
share a name: ``bin/`` comes last so that the launcher wins, and in the
image ``/opt/spearka/bin`` likewise follows ``/usr/local/bin``.

.. list-table::
   :header-rows: 1
   :widths: 24 40 36

   * - Name
     - Script
     - What it does
   * - ``spearka-chat``
     - ``client/spearka-chat.sh``
     - the assistant
   * - ``spearka-chat <group>``
     - ``bin/spearka-chat``
     - a command group (``spearka-chat --help``); ``spearka-chat corpus`` is the
       corpus registry (``/corpus`` in the chat)
   * - ``spearka-chat corpus index-dir``
     - ``bin/spearka-chat``
     - index any tree
   * - ``spearka-chat corpus index``
     - ``bin/spearka-chat``
     - rebuild a build-system corpus with the curated walk
   * - ``serve.sh``
     - ``server/inference/serve.sh``
     - ``llama-server`` alone
   * - ``spearka-docker``
     - ``scripts/docker/spearka-docker.sh``
     - the assistant in a container, this machine's trees mounted
       (:doc:`/start/container`)
   * - ``spearka``
     - ``scripts/docker/spearka``, also ``/opt/spearka/spearka`` in the image
     - a published image on a machine that has docker and nothing else
       (:ref:`container_run_reds`)

``spearka-chat --help`` lists every flag — permissions, model, corpus — then
the command groups, and is answered before any server is started or any
corpus resolved, so it costs nothing.  The launchers start the programs by
absolute path (``scripts/common/spearka-bin.sh``): ``SPEARKA_BIN_DIR`` when it is
set, else this checkout's ``bin/``, else the programs ``make install`` put on
``PATH``.  The programs read their data files (prompts, tool schemas, rules)
from the tree they were built from; ``SPEARKA_ROOT`` names another one.

``spearka-chat corpus list``, ``add``, ``rm`` and ``scan`` run
``corpus_registry_handle_corpus_command()`` (``cli/corpus_registry.cpp``),
which is also what ``/corpus`` calls inside the chat: one registry and one
implementation.  ``env.sh`` reads ``<config>/local.conf`` as ``spearka-chat.sh``
does, so the programs of ``bin/`` it puts on ``PATH`` find the same state
directory and the same registry.
