.. _uml_classes_data:

=====================================
Classes: retrieval, context and state
=====================================

The classes of the blocks that feed the model and remember what it learned:
Retrieval / RAG, Context Selection, Exploration, Learning and Persistent
State (see :ref:`architecture`), then the entry classes of the commands
that serve them. Each section draws the classes and structs declared in
``src/include/client/<package>/*.h``. Classes
of other packages appear as grey boxes in their own package frame, by name
only. Most behaviour of these packages also lives in free functions
(``embedding_*``, ``context_sources_*``, ``workspace_knowledge_*``...); a
dependency labelled with such a function name means the function links the
two classes, not a method of either.

.. _uml_classes_data_retrieval:

Retrieval
---------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-retrieval.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-retrieval.svg

.. rst-class:: center

*Retrieval: vector store, collections, embedding model and indexers*

``VectorStore`` (``src/include/client/retrieval/vector_store.h``) is SPEAR's
own embedded vector database: one catalog, opened read-write or read-only,
holding one ``VectorCollection`` handle per collection. A collection keeps its
documents in SQLite and its vectors in an HNSW index (``vindex``), in the
distance ``vector_store_space`` it was created with; ``get`` and ``query``
take their filters as the option structs. ``EmbeddingModel``
(``embedding.h``) is the table of known models with the prefixes they need;
the ``embedding_*`` functions embed locally or on a remote GPU and return a
``VectorStoreVectors`` block. ``IndexCorpusFile`` and ``index_dir_file`` are
the files collected by the two indexers, ``spear-chat corpus index`` and
``spear-chat corpus index-dir`` (see :ref:`retrieval`).

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-vector-tables.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-vector-tables.svg

.. rst-class:: center

*Retrieval: tables of the vector store's catalog and collections*

The catalog ``vector-store.sqlite3`` lists the collections; each collection
lives in a directory named after its id, with its own ``items.sqlite3``
(schemas in ``src/client/retrieval/vector_store.cpp``). ``items.slot`` is the
row's position in the HNSW index, and the FTS5 table ``documents`` is kept in
step with ``items`` by triggers, which is what serves ``where_document``
filters.

.. _uml_classes_data_context:

Context Selection
-----------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-context-engine.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-context-engine.svg

.. rst-class:: center

*Context: the token-budgeted context engine*

``ContextEngine`` (``src/include/client/context/context_engine.h``) fits a
``ContextRequest`` into the model's window: it estimates each ``ContextItem``
with a ``TokenEstimator``, keeps protected items, evicts or truncates the
rest by layer and priority, and returns a ``ContextSnapshot`` that says what
was kept, what was dropped (``ExcludedContextItem``), what was cut
(``TruncationDecision``) and the totals per ``context_layer``. The task's
``WorkingState`` enters as one more item.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-context-selection.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-context-selection.svg

.. rst-class:: center

*Context: selecting rules, skills, metadata and standards for a phase*

Before the engine, ``ContextSelector`` (``context_selection.h``) decides which
sources go in at all. The ``context_sources_*`` functions
(``context_sources.h``) turn rules, corpus parts, skills and runtime items
into ``candidate`` records tagged with a ``source_type``;
``DeterministicContextSelector`` filters them against the
``WorkspaceContext`` and the phase, within a ``Budget``, and records one
``ContextSelectionDecision`` per candidate, rejected ones included.
``WorkspaceContext`` (``workspace_context.h``) is the project as the
selection sees it: roots, corpora, build and test commands, declared and
bound standards. See :ref:`context_selection` and :ref:`projects`.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-context-skills.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-context-skills.svg

.. rst-class:: center

*Context: skill library and metadata overlay*

``Skill`` (``skill_library.h``) is one Markdown skill with its frontmatter;
the ``library_*`` operations load the shipped and the user's own libraries
layered, save, and reconcile them with a ``SkillLibraryCollection``, the
abstract search index of skills. ``Correction`` (``metadata_overlay.h``) is
a reviewer's correction of one field of a normative provision, keyed by a
``ProvisionKey`` and checked against the provision's text hash.

.. _uml_classes_data_exploration:

Exploration
-----------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-exploration.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-exploration.svg

.. rst-class:: center

*Exploration: monitors of the coding loop and their verdicts*

Four independent monitors (``src/include/client/exploration/``) watch the
stream of tool actions and each returns its own small verdict object, or
NULL when there is nothing to say. ``ExplorationMonitor`` counts inspections
without a change and emits an ``ExplorationAdvisory``; ``ProgressMonitor``
fingerprints actions to detect a stall and survives a session resume through
``to_dict``/``from_dict``; ``ProgressReview`` produces a periodic
``Review``; ``ScopeMonitor`` reports paths outside the ``TaskScope`` focus.
See :ref:`exploration`.

.. _uml_classes_data_learning:

Learning
--------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-learning.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-learning.svg

.. rst-class:: center

*Learning: causal review, strategy trials and episodes*

``CausalReview`` (``src/include/client/learning/causal_review.h``) compares
the exit results of repeated runs of the same command and, through a
``Comparison`` of two ``CausalReviewObservation``, gives the model a bounded,
advisory note on what changed between them; it is not a causal verdict.
``Trial`` (``strategy_learning.h``) runs one ``ExperimentSpec`` with an
optional ``FocusedCoach``; ``strategy_learning_comparisons()`` aggregates
past trials into ``strategy_learning_comparison`` records.
``EpisodeCollector`` (``trajectory_learning.h``) condenses a task into an
episode that ``EpisodeStore`` keeps in SQLite (table ``episodes``) for
recall; both are held by the ``AgentContext`` and closed by
``trajectory_learning_finalize_context()``. See :ref:`learning_layers`.

.. _uml_classes_data_state:

Persistent State
----------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-state-knowledge.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-state-knowledge.svg

.. rst-class:: center

*State: the workspace knowledge store*

``KnowledgeStore`` (``src/include/client/state/workspace_knowledge.h``) holds
the facts recorded about a workspace, in a local SQLite database and,
optionally, a read-only team ``common`` one. Every ``Record`` carries its
``kind``, ``provenance``, ``workspace_knowledge_verification`` and
``lifecycle``, plus the ``SourceRef`` evidence that lets ``revalidate`` mark
it stale. Each change (``accept``, ``amend``, ``revoke``) bumps ``version``.
``Selection`` is what is shown to the model, ``Outcome`` one step of a
consolidation into the common store, and ``WorkspaceKnowledgeDoor`` the
control-plane door to the store. See :ref:`knowledge`.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-state-tables.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-state-tables.svg

.. rst-class:: center

*State: tables of knowledge.sqlite3*

The schema is ``WORKSPACE_KNOWLEDGE_SCHEMA`` in ``workspace_knowledge.h``.
``records`` holds the current state of each record as JSON in ``body``, with
only the columns queries filter on broken out; ``versions`` keeps every
state, keyed by record and version, which is what ``history`` reads. See
:ref:`persistent-state` for where the file lives.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-state-sessions.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-state-sessions.svg

.. rst-class:: center

*State: sessions, events and snapshots*

A session (``session_store.h``) is an append-only log of ``SessionEvent``
plus the latest ``SessionSnapshot``, written by a ``SessionStore``;
``FileSessionStore`` is the implementation on disk. ``SessionHandle`` is the
open session: it numbers events and refuses to resume under an incompatible
``SessionConfiguration``. The snapshot gathers everything a resume needs:
working state, conversation, context items, compaction artifact and the
operation in flight.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-state-replay.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-state-replay.svg

.. rst-class:: center

*State: recording and replaying model sessions*

``RecordingBackend`` and ``ReplayBackend`` (``session_replay.h``) are both
``ModelBackend``: the first wraps the real backend and writes its turns and
tool results to a file, the second plays such a file back instead of calling
a model. ``ResultComparison`` checks each replayed tool result against the
recorded one and reports the divergences.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-state-memory.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-state-memory.svg

.. rst-class:: center

*State: Markdown memory and the result store*

``MarkdownMemoryStore`` (``memory_store.h``) keeps durable memories as a
Markdown file with a metadata sidecar; ``select`` returns a ranked
``MemorySelection`` of ``MemoryRecord``. ``ResultStore`` (``result_store.h``)
keeps large tool outputs by content hash and hands back a
``ResultReference`` to put in the conversation instead.

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-state-tracing.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-state-tracing.svg

.. rst-class:: center

*State: trace events, spans and recorders*

``TraceEmitter`` (``tracing.h``) builds ``TraceEvent`` and passes them to a
``TraceRecorder``: ``JsonlTraceRecorder`` appends JSON lines,
``NullTraceRecorder`` drops them when tracing is off. A ``TraceSpan`` pairs a
started event with its finished or failed one; ``NullTraceSpan`` is its
inert counterpart. The members of the four enums of this section
(``event_type``, ``event_status``, ``memory_scope``, ``memory_source``) and
of ``kind`` and ``provenance`` are elided.

.. _uml_classes_data_programs:

Command entry classes
---------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_data-programs.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_data-programs.svg

.. rst-class:: center

*Command entry classes: one command each*

Each class here is the entry point of one command of ``spear-chat``, drawn in
the frame of its group with, in parentheses, the package that declares it
(``src/include/client/cli/``...), or of the separate program
``spear-embed-probe``.  Each has a single static ``main`` (``CorpusCommand``
adds ``reindex``) that the group's table in
``src/client/spear-chat/chat.cpp`` names; they hold no state, so the diagram
shows only what they reach in other packages.  ``Consolidate`` merges users'
knowledge into the team's common store; ``IndexStatus``, ``CorpusCheck``,
``EmbedProbe`` and ``EmbedWorker`` inspect or serve the vector store and
embeddings; ``StandardCheck`` and ``SandboxProbe`` check a standard and the
sandbox.  ``CorpusCommand``, ``CorpusWhere``, ``MountTrees``,
``SupervisorArchive`` and ``SupervisorWorker`` use only free functions of
``cli``, ``supervisor`` and ``bridge``, hence have no outgoing edge. See :ref:`deployment`.
