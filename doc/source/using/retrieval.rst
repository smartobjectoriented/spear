.. _retrieval:

=========
Retrieval
=========

The assistant is expected to answer questions about specific code bases —
SO3, BitBake-based build systems, LVGL, U-Boot — that no general model has memorised.
Retrieval is what closes that gap.

Corpus
======

The vector store lives in ``vector-store/`` under the state directory
(``~/.local/state/spearka/vector-store`` by default, :ref:`persistent-state`).
It is entirely
rebuildable: nothing in it is authoritative, it is a derived index of source
trees that live elsewhere.

Two ingestion entry points:

``spearka-chat corpus index`` (``retrieval/index_corpus.cpp``)
   Full corpus build across the configured project set.

``spearka-chat corpus index-dir`` (``retrieval/index_dir.cpp``)
   Incremental ingestion of a single directory, for when one tree has moved on
   and a full rebuild would be wasteful.

Both honour ``SPEARKA_DB_PATH`` (``--db-path``), so a test — or a container —
indexes into its own store rather than the one the assistant queries.  Both
answer ``--help`` with their usage and index nothing.

Which tree, and which collection
--------------------------------

``/reindex`` rebuilds the *corpus's* index — its tree and its collection — and
neither is the current directory whenever the session runs outside its corpus,
which is the normal case after a workspace split.  Registered corpora that sit
under that tree are excluded from it: a tree owning an index is never part of
another one, and re-walking them would spend the file cap on trees indexed
elsewhere.

The registry itself is one implementation with two front doors: ``/corpus``
(``list``/``add``/``rm``/``scan``) inside a session and
``spearka-chat corpus`` at the shell, both calling
``corpus_registry_handle_corpus_command()``.

A truncated index is a refusal, not a warning
---------------------------------------------

``spearka-chat corpus index-dir`` walks until it hits ``--max-files`` (60000 by default,
``SPEARKA_INDEX_MAX_FILES``).
Reaching that cap is an **error**: exit 2, nothing embedded, nothing committed,
and the previous index left intact — the staged collection is only swapped in
at the very end.

The reason is that a partial index is not a sample.  It is whichever
directories the walk reached first, and it answers confidently from that
fraction: a build-system tree that vendors QEMU and U-Boot can yield an index
of vendored source with **none** of the build system it exists for, and
nothing fails.  The refusal names the directories that consumed the budget, so
the fix — usually ``--exclude`` on a vendored tree that belongs in its own
corpus — is visible in the message.  ``--allow-partial`` still builds it, for
whoever has a reason.

Cross-cutting notes are registered as a separate ``"shared": true`` corpus.
They are indexed once and attached at retrieval time, so changing a note does
not require rebuilding every project collection.

Which trees are corpora, and how a path resolves, is the registry's business
(:ref:`projects`).

.. _vector-store:

The vector store
================

The store is SPEARKA's own (``src/client/retrieval/vector_store.cpp``): a directory
holding a SQLite catalogue of the collections and, per collection, the
records in SQLite and the vectors and their HNSW graph in memory-mapped files.
Any number of processes may read it while one writes a collection.  The
on-disk format is documented at the top of ``vector_store.h``.

It replaces the ChromaDB store of the Python implementation, and differs from
it on purpose:

* **Its own format.**  A ChromaDB index is not read.  A tree indexed before
  the port must be indexed again (``/reindex`` in a session, or
  ``spearka-chat corpus reindex [NAME]...`` for registered corpora, all of them when
  none is named).  A directory still named ``chromadb/`` is used only
  when it already holds a native store (``vector-store.sqlite3``); otherwise
  the store is ``vector-store/``, and ``spearka-chat`` indexes the corpus on the
  first launch that finds none.
* **No embeddings in query results.**  A query returns ids, documents,
  metadata and distances; asking it for the embeddings is an error.  Reading
  records by id or filter can still return their vectors.
* **Scalar metadata only.**  A metadata value is a string, an integer, a
  float or a boolean, never a list.

Federated and shared corpora
============================

A session retrieves from more than its own corpus when either applies:

``"corpora": ["a", "b"]`` on the project
   A :term:`federation` of one tree's parts — a kernel question, a userspace question
   and a bootloader question all belong to the same checkout.

``"shared": true`` on a corpus
   Attached to **every** session.  Cross-cutting knowledge belongs to no single
   tree: the build system is not the property of one product checkout, and
   without this it would have to be redeclared in every project.

``--with NAME`` adds one for a single session and ``--without NAME`` removes
any of them, so a shared corpus is never a sentence.

They are **not merged into one index**.  Each contributes its own top-k and
Reciprocal Rank Fusion merges the rankings, so the first hit of a small corpus
weighs as much as the first of a large one.  Merging would let size decide:
U-Boot holds 11298 indexable files against SO3's 1482, and kernel code would
compete 7-to-1 for the same twelve slots.

Federated and shared corpora *add to* the session's own index rather than replacing it.
The prefix rewrites each chunk's ``# File:`` header so the path is usable from
where the tools actually run — relative while the corpus sits under the launch
directory, **absolute** otherwise, because ``../../../srv/src/...`` is both
unusable and refused by the command policy.  Absolute paths outside the
workspace are readable (:doc:`/harness/security_model`), so what the model is shown is
what it can open.

.. _retrieval-measured-effect:

Measured effect
---------------

On 37 questions about a BitBake-based build system, scored on whether the answer
names the real identifiers:

.. list-table::
   :header-rows: 1
   :widths: 46 27 27

   * - Retrieval
     - Identifier recall
     - Fully answered
   * - none (cold)
     - 18–19 %
     - 3–5 / 37
   * - one corpus
     - 88–89 %
     - 31–32 / 37
   * - federation of three
     - **90 %**
     - **32 / 37**

The federation's gain on the headline is within noise; its real effect is a
redistribution — the storage section went from 60–70 % to 90 %, while two
others each lost one identifier to the increased competition for the twelve
slots.  The five questions that still fail all had a *full* context budget, so
what remains is the model not naming an identifier it was shown: a behaviour
gap, not a retrieval gap.

Prompt assembly
===============

On the :term:`normative runtime`, a turn's context is composed by ``ContextEngine``
from explicit layers (an implementation turn on the :term:`coding core` builds its own
request from the project's rules, :term:`workspace knowledge`, skills and admitted
external capabilities, and reads the tree through its tools instead of from
retrieved chunks):

#. system and tool-use guidance;
#. matching project rules;
#. the current ``WorkingState`` projection;
#. compacted and recent conversation;
#. the skills the workspace's scope admits, and retrieved corpus chunks;
#. bounded tool evidence.

Every item retains provenance, priority and a token estimate.  Stable rules do
not contain current plan, failure or verification state.  Those dynamic facts
come from the WorkingState layer.

Workspace knowledge, rules and skills
=====================================

What a workspace keeps across sessions is its workspace knowledge
(:ref:`knowledge`), selected by exact workspace and lifecycle, never by
resemblance.  Rules, skills and orientation maps are selected the same way,
deterministically (:ref:`context_selection`).

.. _embedding-offload:

Embedding on another machine
============================

Embeddings are computed by an OpenAI-compatible ``/v1/embeddings`` endpoint,
named by ``SPEARKA_EMBED_URL`` or ``active-embed-url.conf`` in the configuration
directory.  Without
one, ``spearka-chat`` starts ``llama-server`` in router mode on loopback
(``server/scripts/serve-embed.sh``, port 8011) when the GGUF models are
installed, and later sessions reuse it.  That server lists the models of the
registry under their names — ``BAAI/bge-m3`` and
``intfloat/multilingual-e5-large`` — and loads each on first use;
``client/deploy/install.sh`` fetches the active one
(``server/scripts/fetch-embed-models.sh``).  The active embedder is
``SPEARKA_EMBED_MODEL``, else ``active-embedder.conf`` in the configuration
directory; when neither names a model of the registry it is ``BAAI/bge-m3``,
which is also the store's own model (``store-default`` and ``chroma-default``
are former names of it).  The history search index uses the active embedder
too, and is rebuilt from the archive when the embedder changes.
A client refuses an endpoint that does not list the model a collection was
indexed with.  A corpus indexed with a model no longer served, such as
``all-MiniLM-L6-v2``, is reported at session start and by
``spearka-chat corpus status``: run ``/reindex``.

Corpus embedding is the one stage worth moving.  Measured on identical real
chunks (median 1533 characters): 28 chunks/s on the laptop's RTX 4060 against
279 on an RTX PRO 6000.  Reading and chunking 984 files takes 0.17 s, so
indexing *is* embedding.  Only the compute moves — chunking and the vector-store
writes stay local, so there is no source tree to mirror and no index to copy
back.

Each batch is one ssh session, kept alive by ``ServerAliveInterval``.  If the
laptop sleeps mid-batch, the host drops the session, ssh notices within a
minute of waking, and the batch is sent again, up to three times: the worker
keeps no state, so the index loses nothing but that batch's time.

The container follows the same configuration: the launcher passes it the host,
the ssh options and the worker command of ``active-embed-remote.conf`` and
``active-embed-remote-cmd.conf``.  No key of the host enters it; it uses its own
of the same name under ``<state>/home``, else the ssh agent.  A host that does
not answer fails the indexing and leaves the previous index in place;
``SPEARKA_EMBED_REMOTE= spearka`` embeds in the container, on the processor.

Queries are never offloaded: one sentence per turn embeds in 44 ms here
against 58 ms there plus the round trip, so the laptop wins.

The client sends the semantics; the worker executes
---------------------------------------------------

The client and the worker speak a versioned protocol, defined in
``src/include/common/sp_embed_protocol.h``.  Every field that decides what a vector *means*
travels in the request:

.. list-table::
   :header-rows: 1
   :widths: 34 22 44

   * - Decision
     - Decided by
     - Why
   * - model, prefix, sequence cap, normalisation, batch size
     - **client**
     - they define the collection, and the client owns the collection
   * - device, which card, dtype
     - **server**
     - properties of the machine, which a laptop cannot know

The worker has **no model registry**, no default prefix and no per-model
branch.  That is the correction this protocol exists to make: the worker it
replaces imported the client's module on the GPU host and read the client's
registry from whichever copy was installed there, so the document prefix, the
cap and the normalisation were decided by a file nobody was comparing against
the client's.  A collection filled with two different prefixes is inconsistent
in a way no later query reports — results merely get worse.

``spearka_embed_protocol`` is carried and checked in both directions.  A
mismatch is refused, naming both numbers, and is never negotiated down: two
sides that still parse each other's bytes while disagreeing about who applies
the prefix would produce vectors that are subtly wrong and perfectly
well-formed.

``server/embed/README.md`` is the deployment contract — what to copy, how to
configure it, and how to verify it without indexing anything.

A configured destination is required, never preferred
-----------------------------------------------------

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Configuration
     - Behaviour
   * - no destination
     - embedding on the local endpoint, a valid deployment
   * - destination configured
     - remote, **or an error**.  Never a local substitute.

Falling back to local compute when the remote embedder fails looks like a
kindness — a slower index beats a failed one.  It is not.  The two devices
load the same weights and do not produce the same vectors, so a collection
half-filled from each is quietly inconsistent.  ``RemoteEmbeddingError`` is
raised and never swallowed.

For the same reason, an index is rebuilt rather than extended after a change
of embedding stack: the GGUF models served by ``llama-server`` do not
reproduce, bit for bit, the vectors of the PyTorch models the Python
implementation used.  **Changing the batch size changes the vectors** as
well, on 16-bit weights well above float32 noise, though far below anything
retrieval can notice.

Retrieval budget
================

Retrieval competes with the conversation for the context window (asked of the
server at startup, 32 768 tokens when it cannot say).  Two mechanisms keep it
bounded:

* the number and size of retrieved chunks are capped at assembly time;
* tool output is truncated before it reaches the model — 10 000 characters on
  the normative runtime, 50 000 on the coding core.

The second one matters more than it looks.  A single ``make`` on a failing
build can emit hundreds of kilobytes; without truncation one tool call would
evict the entire conversation and the assistant would lose the thread of what
it was doing.
