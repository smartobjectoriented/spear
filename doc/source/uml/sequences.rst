.. _uml_sequences:

============
Interactions
============

The main runtime interactions, each traced through the code that performs it.
Participants are classes, functions or processes that exist in the source
tree; messages are the functions they call. A box that groups several
functions of one file (``corpus_search``, ``session_workspace``) is named after
that file.

.. _uml_seq_chat_turn:

One chat turn in spearka-chat
-----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-chat-turn.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-chat-turn.svg

.. rst-class:: center

*One spearka-chat turn, from the operator's line to the printed reply*

``chat_loop()`` in ``src/client/spearka-chat/chat.cpp`` reads a line, lets the
slash and bang commands take it first, and hands everything else to
``model_turn()``. Retrieval runs before classification: the turn's scope
(``answer_scope_of()`` in ``src/client/task/classification/answer_scope.cpp``)
and the standard binding only decide what is selected afterwards.
``turn_context_select_turn_context()`` (``src/client/cli/turn_context.cpp``)
gathers rules, skills, workspace knowledge and the retrieved context as
candidates, and ``DeterministicContextSelector::select()``
(``src/client/context/context_selection.cpp``) keeps them per phase. The
``TaskController`` (``src/client/task/task_controller.cpp``) then picks the
path: the MIXED orchestration, the coding core, or the legacy loop of the
normative runtime (``src/client/agent/integration/agent_runtime.cpp``). See
:ref:`request_classes` and :ref:`context_selection`.

.. _uml_seq_tool_call:

A confined tool call by the coding core
---------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-tool-call.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-tool-call.svg

.. rst-class:: center

*A terminal call of the coding core crossing SpearkaHost, the policy and the command runner*

The coding loop (``run_calls()`` in ``src/client/agent/loop.cpp``) never runs a
command itself: ``dispatch_execute()`` (``src/client/agent/dispatch.cpp``) asks
the ``Host`` to authorize, then to run. ``SpearkaHost``
(``src/client/harness/control_plane.cpp``) forwards both to the ports of
``src/client/cli/tool_routing.cpp``, where ``ToolRouter::authorize()``
(``src/client/harness/tool_router.cpp``) applies the registry, role, scope and
write-gate policy. The command then goes through ``CommandPolicy``
(``src/client/harness/safeguards/command_policy.cpp``) and is executed by
``ToolRuntimeCommandRunner::run()`` (``src/client/harness/execution/``),
in a process group of its own under the wall timeout. Every call,
refused ones included, ends as a ``ToolRecord``. ``record()`` in
``agent_core_turn.cpp`` turns each record into verdict evidence. The
implementation verdict is computed from these records, never from the model's
account. See :ref:`tool_harness` and :ref:`isolation`.

.. _uml_seq_browser:

A browser call and the pairing of SPEARKA Chrome
------------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-browser.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-browser.svg

.. rst-class:: center

*browser_call from the coding core to the user's Chrome, with the first pairing*

``browser_list`` and ``browser_call`` (:ref:`browser`) leave the coding core as the other
tools do, but ``SpearkaHost`` hands them to ``port_browser()``
(``src/client/cli/tool_routing.cpp``), which gives the step its own
liveness allowance: the user may take five minutes to approve.
``tool_handlers_registered_browser_call()``
(``src/client/cli/tool_handlers.cpp``) stands every gate before the browser
is reached: the turn's restriction for a call that changes something, the
session's ``browser`` capability, the image's own files under
``/run/spearka-browser``, the tool's declaration in the listing, its arguments
checked against it, and the operator's confirmation in ASK.  The
``McpProvider`` runs ``controller.py`` (``spearka-chrome/playwright/``), whose
``EmbeddedBrowser`` checks the arguments once more against its allowlist and
starts Playwright's MCP server.  That server publishes a one-use loopback
address in a private ``pairing.txt``, never in an MCP answer.  On the host,
the watcher of ``native-host.py`` (``spearka-chrome/host/native_messaging.py``)
lists the pending requests through ``show_pairing.py`` and opens the
extension's approval page; only the user's *Allow* makes the extension claim
the address through native messaging.  When the extension has not answered
``ready`` after twelve seconds, the controller of an interactive
``spearka-chat`` prints the address on its terminal for a manual pairing.
After every turn ``tool_handlers_browser_release()`` closes the controller,
so the next turn pairs again, without a prompt when the user already
approved this Chrome session.

.. _uml_seq_retrieval:

A retrieval query against the vector index
------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-retrieval.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-retrieval.svg

.. rst-class:: center

*A query embedded locally, searched densely and lexically, fused into the turn's context*

``corpus_search_retrieve_context()`` (``src/client/cli/corpus_search.cpp``)
runs ``retrieve_one()`` per selected corpus. The query vector comes from
``embedding_embed_query()`` (``src/client/retrieval/embedding.cpp``), which is
never offloaded: it calls the endpoint named by ``SPEARKA_EMBED_URL``, by
default the ``llama-server`` that ``docker/embed-endpoint.sh`` starts on
loopback. The
dense list from ``VectorCollection::query()``
(``src/client/retrieval/vector_store.cpp``) and one lexical list per
identifier term are fused by reciprocal rank (``corpus_search_rrf()``), then
cut at ``CORPUS_SEARCH_MAX_CONTEXT_CHARS``. A corpus that fails is skipped
rather than failing the turn. See :ref:`retrieval` and :ref:`vector-store`.

.. _uml_seq_indexing:

Indexing a corpus with the embedding offload
--------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-indexing.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-indexing.svg

.. rst-class:: center

*spearka-chat corpus reindex with the document embeddings computed on the inference host over ssh*

``CorpusCommand::reindex()`` (``src/client/cli/corpus_command.cpp``)
binds the session to each registered corpus in turn and calls
``corpus_search_reindex()`` (``src/client/cli/corpus_search.cpp``), as
``/reindex`` does: it runs ``index_dir_main()`` (or ``index_corpus_main()``
for a curated corpus) in the same process, with the arguments of
``spearka-chat corpus index-dir`` (or ``index``). ``build()`` in
``src/client/retrieval/index_dir.cpp`` writes into a ``<name>__building``
collection and commits it only at the end (:ref:`uml_state_vector_collection`).
When a remote target is configured, ``embedding_embed_remote()`` sends the
chunks over ssh to ``EmbedWorker::main()``
(``src/client/cli/embed_worker.cpp``)
in slices of ``SPEARKA_EMBED_REMOTE_BATCH``. Only an ssh failure (exit 255,
``SSH_FAILED``) is retried, at most ``REMOTE_ATTEMPTS`` times with a
``REMOTE_RETRY_PAUSE`` wait. Any other non-zero exit raises
``RemoteEmbeddingError``. See :ref:`embedding-offload`.

.. _uml_seq_normative:

A normative request and its evidence
------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-normative.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-normative.svg

.. rst-class:: center

*A standard-bound question answered from retrieved provisions, then guarded*

On a bound turn the ``TaskController`` first pins the binding
(``pin_standard()``). The legacy loop of ``AgentRuntime`` then runs under a
``StandardAnswerPolicy`` (``src/client/standard/standard_answer_policy.cpp``).
The policy issues one retrieval before the model's first round
(``opening()``) and may inject one more at the answer boundary. Each injected
call reaches ``StandardToolService`` (``src/client/standard/standard_tools.cpp``)
through the same tool executor and router as the model's own calls.
``Finalization::mixin_result()`` (``src/client/completion/agent_finalization.cpp``)
hands the answer to ``finalize()``, which runs the evidence, conformance,
precedence, claims and provenance guards in series. A claim or a compliance
verdict without a retrieved clause behind it is replaced, not passed through.
See :ref:`standards`, :ref:`guards` and, for a change under a standard,
:ref:`mixed_mode`.

.. _uml_seq_container_start:

The container start of a project image
--------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-container-start.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-container-start.svg

.. rst-class:: center

*spearka inside a project: hand-over to the project launcher, docker run, project knowledge merged*

The general launcher (``scripts/docker/spearka``, reached through
``scripts/spearka``) walks up from the working directory. When it finds a
``spearka-private/image.env``, it ``exec``\ s that project's own launcher, the
same script installed by ``scripts/spearka-init``. That launcher reads
``image.env`` and ``local.conf``, chooses the local image before the registry
one, mounts the index volumes and passes ``SPEARKA_PROJECT_PRIVATE`` when it is
started inside the project. The project tree is mounted, so the session
reads its knowledge layer, ``spearka-private/client/knowledge``, in place
above its directory (:ref:`knowledge_layers`). In the container,
``docker/entrypoint.sh`` sources ``docker/project-content.sh``, which merges
``rag/knowledge.sqlite3`` of that layer into a session-local copy of the
common state with ``spearka-chat setup consolidate``. The image is never
written. See :ref:`container` and :ref:`projects`.

.. _uml_seq_knowledge_publish:

Publishing a project's knowledge
--------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/sequences-knowledge-publish.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/sequences-knowledge-publish.svg

.. rst-class:: center

*spearka-knowledge-publish merging a user's knowledge into spearka-private/client/knowledge/rag/knowledge.sqlite3*

``scripts/spearka-knowledge-publish`` needs only docker: it runs the image's own
``spearka-chat setup consolidate`` (``Consolidate::main()`` in
``src/client/cli/consolidate.cpp``) with the user's state mounted read-only
and ``spearka-private/client/knowledge/rag`` read-write. Without ``--apply`` the common store is an
in-memory copy, so the run only reports. ``workspace_knowledge_consolidate()``
(``src/client/state/workspace_knowledge.cpp``) classifies each record of the
project's workspaces (``WORKSPACE_KNOWLEDGE_ADDED`` … ``_CONFLICT``). Only
additions, updates and revocations are written. A conflict makes the command
exit 1. The committed file is what the next container start merges
(:ref:`uml_seq_container_start`). See :ref:`knowledge`.
