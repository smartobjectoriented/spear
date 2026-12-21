.. _configuration:

Configuration reference
#######################

Every session setting below is both a command-line flag and an environment
variable. **The flag wins.** The authoritative list is the one the program
prints:

.. code-block:: console

   $ spearka-chat --help

This page groups the same settings by what they govern, and records the files
they live in.

Files
*****

``<config>`` is the configuration directory (``SPEARKA_CONFIG_DIR``, else
``$XDG_CONFIG_HOME/spearka``, else ``~/.config/spearka``) and ``<state>`` the
state directory below (:ref:`directory_layout`).  ``client/`` holds only
tracked content; nothing is written there.

.. list-table::
   :header-rows: 1
   :widths: 34 20 46

   * - File
     - Tracked
     - Holds
   * - ``<config>/projects.json``
     - no
     - the corpus registry for this machine; ``spearka`` binds its trees and
       the file itself into the container
   * - ``client/projects.example.json``
     - yes
     - the template for the above
   * - ``<config>/local.conf``
     - no
     - the machine configuration: the one file that names what this
       deployment keeps outside the checkout. Read by the launchers, by
       ``env.sh`` and by the image scripts (``scripts/docker/build.sh``,
       ``spearka-image``). Written by ``spearka-chat setup machine-config``
       (``scripts/spearka-configure``), which keeps what follows its
       local-additions marker.  It also names the pod of ``--remote``
       (``POD_*``) and the inference host of ``--reds`` (``REDS_*``,
       ``SPEARKA_REDS_KEY``)
   * - ``client/local.conf.template``
     - yes
     - its shape, every setting commented, and a full example configuration
       at the end; copy it as ``<config>/local.conf`` to fill it by hand
   * - ``<config>/active-*.conf``
     - no
     - the served model, its LoRA adapter, the GPU, the embedder and where
       embedding runs (:ref:`directory_layout`)
   * - ``<config>/capabilities.json``
     - no
     - the external capability providers (:ref:`capabilities`);
       ``SPEARKA_CAPABILITIES_FILE`` names another file
   * - ``<state>/active-backend.conf``
     - no
     - the backend chosen last (state, not configuration)
   * - ``<project>/spearka-private/local.conf``
     - yes, in the project
     - the project's settings, read after ``<config>/local.conf``: its
       corpora (``SPEARKA_PROJECT_CORPORA``), the inference host the project
       uses (``REDS_HOST``, a default ``SPEARKA_REDS_KEY``), an optional
       ``SPEARKA_IMAGE``. A base spearka-private has one too, sourced from
       ``<config>/local.conf``
   * - ``<project>/spearka-private/image.env``
     - yes, in the project
     - the project's image names, written by ``spearka-init``
   * - ``<project>/spearka-private/registry-ca.crt``
     - yes, in the project
     - the registry's certificate when it is a site's own, trusted by
       ``spearka-client-setup.sh``
   * - ``client/knowledge/``
     - yes
     - the harness's knowledge layer: rules, skills, benches, corpus
       declarations (:ref:`knowledge_layers`); a project's
       ``spearka-private/client/knowledge`` is read over it
   * - ``server/runtime/manifest.json``
     - yes
     - the pinned inference runtime

.. important::

   The untracked files are the boundary between the platform and the machine.
   A host, an account, a card identifier or somebody's home directory in a
   tracked file is a disclosure — the public-boundary tests exist to catch
   exactly that.

Endpoint and model
******************

.. list-table::
   :header-rows: 1
   :widths: 38 62

   * - Flag / variable
     - Meaning
   * - ``--api-base`` · ``SPEARKA_API_BASE``
     - OpenAI-compatible endpoint URL
   * - ``--provider``
     - ``openai-compatible`` (default) or ``anthropic``
   * - ``--model``
     - model id
   * - ``--ctx`` · ``SPEARKA_CTX``
     - context window in tokens (default: asked of the server, else 32768)
   * - ``--temp`` · ``SPEARKA_TEMP``
     - sampling temperature (default 0.25)
   * - ``--max-tokens`` · ``SPEARKA_MAX_TOKENS``
     - cap on one reply
   * - ``--thinking`` · ``SPEARKA_THINKING``
     - ``unrestricted`` (default), ``off`` or ``bounded``: the model's
       reasoning in coding-core calls (:doc:`/model/backends`)
   * - ``--thinking-budget`` · ``SPEARKA_THINKING_BUDGET``
     - reasoning tokens per model call, with ``bounded`` only; no default
   * - ``SPEARKA_TOKEN_TIMINGS``
     - ``0`` stops asking llama.cpp for per-token counts (default: asked)
   * - ``SPEARKA_RESPONSE_MAX_TOKENS``
     - cap on one model response of a coding turn, reasoning included
       (default 49152); a response cut there is retried and then reported as
       truncated, never as complete
   * - ``ANTHROPIC_API_KEY``
     - Anthropic credential; an ``ant auth login`` session is used when it is
       unset

Corpora and retrieval
*********************

.. list-table::
   :header-rows: 1
   :widths: 38 62

   * - Flag / variable
     - Meaning
   * - ``--corpus`` (``--project``, ``--checkout``)
     - force a registered corpus
   * - ``--here``
     - treat the current directory as an ad-hoc corpus
   * - ``--with`` / ``--without``
     - federate or drop a corpus, for one session
   * - ``--corpus-root`` · ``SPEARKA_CORPUS_ROOT``
     - prefix for relative corpus paths
   * - ``--db-path`` · ``SPEARKA_DB_PATH``
     - the vector store directory
   * - ``--embed-remote`` · ``SPEARKA_EMBED_REMOTE``
     - ssh host that embeds the corpora

Authoritative standards
***********************

.. list-table::
   :header-rows: 1
   :widths: 44 56

   * - Flag / variable
     - Meaning
   * - ``--standard-embed-model`` · ``SPEARKA_STANDARD_EMBED_MODEL``
     - embedding model for ``/standard`` indexes (default ``BAAI/bge-m3``;
       ``--embed-model`` on the command wins)
   * - ``--standard-embed-revision`` · ``SPEARKA_STANDARD_EMBED_REVISION``
     - its revision (default: the cached one; ``--embed-revision`` wins)
   * - ``--standard-embed-device`` · ``SPEARKA_STANDARD_EMBED_DEVICE``
     - ``cpu`` (default) or ``cuda``, for a local build
   * - ``--standard-embed-remote`` · ``SPEARKA_STANDARD_EMBED_REMOTE``
     - ssh host allowed to embed a **public** standard
   * - ``SPEARKA_STANDARDS_ROOT``
     - the normative store

None of these is needed: ``/standard ingest`` and ``/standard rebuild`` take
``--offload``, ``--local``, ``--embed-model`` and ``--embed-revision``
(``/standard help rebuild``), and the defaults cover the usual case.

.. warning::

   ``--offload`` and ``SPEARKA_STANDARD_EMBED_REMOTE`` send document text to
   another host.  A licensed document goes there only with ``--offload`` on
   the command.

Permissions and execution
*************************

.. list-table::
   :header-rows: 1
   :widths: 38 62

   * - Flag / variable
     - Meaning
   * - ``--safe``
     - read-only; the default when no mode is given. No network
   * - ``--ask`` (``--confirm``, ``--no-bypass``)
     - confirm each edit and command, network use included
   * - ``--auto`` (``-y``, ``--yolo``, ``--bypass-permissions``)
     - run without asking; network available
   * - ``--no-network``
     - no network in any mode: commands classified as needing it and the
       Web tools are refused; a command's own sockets are cut only by
       ``SPEARKA_DOCKER_NETWORK=none``
   * - ``--single-root``
     - restrict writes to the launch directory
   * - ``--max-commands`` · ``SPEARKA_MAX_COMMANDS``
     - tool calls per task (default 500, doubled for a change request unless
       set; ``SPEARKA_QUESTION_COMMANDS`` overrides it for a question). A call
       past it is refused before it runs, and the turn ends on
       ``tool_budget_exhausted`` with a handoff, never as a success
   * - ``/budget N`` · ``/budget N <request>`` · ``/budget off``
     - lower that limit to N for every following turn, or for one request
       only (the local supervisor's ``max_tool_calls``)
   * - ``SPEARKA_CAUSAL_REVIEW``
     - experimental reasoning guidance and bounded comparisons of observed
       command exit results in live coding turns (default 1, 0 disables).
       Advisory only; does not change permissions or verification.
   * - ``SPEARKA_EVIDENCE_REDIRECTS``
     - number of advisory reminders about repeated unchanged observations
       per turn (default 2, 0 disables). Repeated reads and searches still
       execute.
   * - ``--max-tool-rounds`` · ``SPEARKA_MAX_TOOL_ROUNDS``
     - model rounds per task (default 250, doubled for a change request unless
       set; ``SPEARKA_QUESTION_ROUNDS`` overrides it for a question)
   * - ``SPEARKA_MAX_TURN_SECONDS``
     - wall-clock limit of one turn (default 14400)
   * - ``SPEARKA_TURN_LIVENESS``
     - seconds a turn may show no sign of life before it is cancelled
       (default 900); a running command is judged by its own timeout
   * - ``SPEARKA_HARNESS_STEP_ALLOWANCE``
     - seconds one harness step (authorization, a write) may take (default 300)
   * - ``SPEARKA_STALL_THRESHOLD``
     - actions without progress before the progress monitor gives advisory
       guidance (default 8); not a hard limit on tool calls
   * - ``SPEARKA_OBSERVE_COMMANDS``
     - programs the deployment declares as observers (names separated by
       spaces or commas): they read the workspace and write only under
       ``$TMPDIR``, so they run as read-only commands, in SAFE too
   * - ``SPEARKA_REFUSAL_REPEATS``
     - how many times a turn may repeat an operation already refused before
       it is stopped (default 5)

Container
*********

Read by the ``spearka`` launcher from ``<config>/local.conf``, then from the
project's ``spearka-private/local.conf`` when it runs in a project. The
container's privileges and limits are Docker's (:ref:`isolation`).

.. list-table::
   :header-rows: 1
   :widths: 38 62

   * - Variable
     - Meaning
   * - ``SPEARKA_DOCKER_NETWORK``
     - ``docker run --network``; default ``host``, which the localhost
       tunnel to the inference host needs
   * - ``SPEARKA_DOCKER_MEMORY``
     - memory bound of the container, swap included; default three
       quarters of the machine's memory
   * - ``SPEARKA_DOCKER_PIDS``
     - ``--pids-limit``; default 4096
   * - ``SPEARKA_DOCKER_CPUS``
     - ``--cpus``; unset by default
   * - ``SPEARKA_DOCKER_READ_ONLY``
     - ``0`` drops the read-only root filesystem; default ``1``
   * - ``SPEARKA_DOCKER_ARGS``
     - further ``docker run`` arguments, split on blanks
   * - ``SPEARKA_DOCKER_SSH_AGENT``
     - ``0`` keeps the host's ssh-agent out of the container; default ``1``,
       its socket bound when ``SSH_AUTH_SOCK`` names one

Session state and audit
***********************

.. list-table::
   :header-rows: 1
   :widths: 38 62

   * - Flag / variable
     - Meaning
   * - ``--state-dir`` · ``SPEARKA_STATE_DIR``
     - where the session accumulates; unset or empty,
       ``$XDG_STATE_HOME/spearka``, else ``~/.local/state/spearka``
   * - ``SPEARKA_COMMON_STATE_DIR``
     - common state, read under the user's own and never written; unset by
       default, set by the image (:ref:`common-state`)
   * - ``--operator`` · ``SPEARKA_OPERATOR``
     - operator name recorded in the audit trail
   * - ``--fresh`` · ``SPEARKA_FRESH=1``
     - start without the corpus's stored conversation, and leave it as it is;
       workspace knowledge, rules and configuration still apply
   * - ``SPEARKA_KNOWLEDGE_DB``
     - the workspace knowledge store (default ``knowledge.sqlite3`` under
       the state directory; :ref:`knowledge`)
   * - ``--trace`` · ``SPEARKA_TRACE``
     - record a runtime JSONL trace
   * - ``--trace-file`` · ``SPEARKA_TRACE_FILE``
     - trace destination
   * - ``--record`` · ``SPEARKA_RECORD_TURNS``
     - record this session's model turns to a file
   * - ``--replay`` · ``SPEARKA_REPLAY_TURNS``
     - replay a recorded file instead of calling the model

The state directory
===================

.. code-block:: text

   <state>/
     vector-store/                     the retrieval index (SPEARKA_DB_PATH moves it)
     audit/
       sessions/<id>/events.jsonl      the turn-by-turn event stream
       sessions/<id>/snapshot.json     the conversation it ran on
       tool-actions.jsonl              metadata-only action log
       runtime-trace.jsonl             the runtime trace
       checkpoints/                    file contents captured before a mutation
     standards/                        the normative store
     knowledge.sqlite3                 workspace knowledge
     rules-learned.md                  the rules taught with /recall
     history-adhoc-<tag>.json          per-corpus conversation history
     trajectories.jsonl                rated trajectories, for fine-tuning
     active-backend.conf               the backend chosen last
     llama-server.log                  the local server spearka-chat --local starts

``<tag>`` is derived from the corpus root, so history follows the tree rather
than the directory you happened to launch from. A session resumes
the stored conversation of its corpus unless it is started with ``--fresh``.

.. note::

   Pointing ``SPEARKA_STATE_DIR`` at a fresh directory gives a session that
   carries nothing: no history, no workspace knowledge, no audit. That is the supported
   way to get a clean run.

Not configuration
*****************

Many other ``SPEARKA_*`` variables exist in the source. They are internal
thresholds and test hooks, not a user-facing interface, and they are
deliberately absent from ``--help``. Treat what ``--help`` prints as the
supported surface; anything else may change without notice.

.. seealso::

   :ref:`Model backends <backends>` · :ref:`Projects and corpora <projects>` ·
   Web research and the supervisor: :doc:`/using/web_research` and
   :doc:`/using/supervision`

Web search and source-backed sessions
*************************************

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Setting
     - Effect
   * - ``SPEARKA_BRAVE_API_KEY``
     - Optional controller-side credential selecting the official Brave
       Search API instead of keyless DDGS. Never put the key in a prompt,
       command argument or project document.
   * - ``SPEARKA_SOURCE``
     - Source checkout for the source-backed launcher (default
       ``/opt/llm/spear`` in the container); changes apply to new snapshots.

See :doc:`/harness/exploration`, :doc:`/using/web_research` and
:doc:`/using/supervision` for the behavior and its limitations.
