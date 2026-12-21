.. _operations:

==============================
Operations and troubleshooting
==============================

What to look at when something misbehaves, and where each state is reported.
Checking that a deployment is healthy end to end is the last step of setting
up the inference host (:doc:`/model/inference_host`, *Verifying the whole*);
changing the model it serves is in :doc:`/model/model_serving`.

.. _troubleshooting:

Symptoms
========

The symptoms below are the ones that come up in practice, with what each one
actually means.

No corpus index
---------------

*Symptom* — answers are vague, name nothing from the tree, or say the project
could not be searched.

Retrieval is not a refinement. The same model answers a small fraction of
build-system questions cold and the large majority with the corpus injected;
running without an index is running a different and much worse assistant.

.. code-block:: console

   $ spearka-chat
   > /corpus                    # is this tree registered, and indexed?
   > /reindex                   # build or rebuild the index

For a tree you are passing through, ``--here`` registers it ad hoc. For one you
return to, register it properly with ``spearka-chat corpus add`` and set
``autoindex`` so a missing index is built on sight.

An index built with a retired embedder
--------------------------------------

*Symptom* — the session start or ``spearka-chat corpus status`` reports a
collection "indexed with all-MiniLM-L6-v2, which is no longer served:
/reindex", and retrieval answers nothing from it.

``BAAI/bge-m3`` is the one default embedder (:ref:`embedding-offload`); a
collection embedded with another model cannot be queried with it.  ``/reindex``
in a session on that corpus, or ``spearka-chat corpus reindex <name>``, rebuilds
it.

Backend unavailable
-------------------

*Symptom* — the session starts and the first turn never returns, or fails with
a connection error.

Check the endpoint directly:

.. code-block:: console

   $ curl -s "$SPEARKA_API_BASE/models"

``SPEARKA_API_BASE`` is the endpoint the session talks to, ending in ``/v1``;
the port each backend listens on is in :doc:`/model/backends`.  The banner
names the backend the session is talking to. If it names one you did
not expect, a remembered choice in ``active-backend.conf`` is being reused —
pass the backend flag explicitly.

Where the backend is reached over an SSH tunnel, the flag opens the tunnel but
does not start the server on the far side.

Requests refused whole
----------------------

*Symptom* — a turn fails with an error from the server rather than a bad answer.

Usually the context window. ``--ctx`` is what the client budgets against, not a
request to the server; setting it above what the server serves produces
requests the server rejects entirely. Lower it to the server's real window, or
lower ``--max-tokens``.

No standard bound
-----------------

*Symptom* — a question about a specification is answered from the source tree,
with no citations.

.. code-block:: text

   /standard status          what is bound right now
   /standard list            what has been ingested
   /standard use <id> <rev>  bind one

The binding is machine-wide, so another session may have changed it. A bound
turn announces itself:

.. code-block:: text

   ⎿  bound standard: ACME-1234.5 2019-R2023 — normative claims are grounded
      in it and cited

If that line is absent on a question you meant as normative, the turn ran
unbound. Rephrase it as a question about the document — asking what something
*means*, how it *works* or how it should be *read* — rather than as a request
to do something.

The answer was withheld
-----------------------

*Symptom* — instead of an answer, a line saying the evidence does not support
it, and a list of the clauses that were read.

This is a result, not a fault. The named condition tells you what to supply;
:ref:`Normative answer guards <guards>` lists each one and the usual next step. The
most common are an ambiguous citation — name the provision kind as well as the
ordinal — and an unsupported count, where the document may simply not state a
bound.

Stale or missing evidence
-------------------------

*Symptom* — the agent is told a file is unchanged since it last read it, or that
a retrieval returned something it has already seen.

Both are deliberate: re-reading what has not changed spends the context window
for nothing, and a write puts the file back in play. If the
agent is looping over the same area without progress, it is usually short of a
*different* file rather than short of that one: say which.

A ``source_id`` from an earlier turn cannot be fetched. Evidence is
dereferenced only by the turn that retrieved it.

Build or test failure during agent work
---------------------------------------

*Symptom* — the agent's own validation fails repeatedly.

If the loop persists, the usual causes are a test command in ``projects.json``
that does not run in this environment, or a requirement that cannot be reached
by an automated test at all — which is an acceptable thing to state.

Network disabled
----------------

*Symptom* — a fetch or a search fails, and nothing suggests a proxy.

Command network access is a property of the permission mode, and ``--no-network``
takes it away from every mode (:doc:`/harness/security_model`, *Execution
modes*): a refusal means the session's mode has no network, or the session was
launched with ``--no-network``.  A search or a fetch that fails *with* network
granted reports the provider's failure as its own outcome — "provider
failure" is never reported as "no results" — and the model's own web tools
(``search_internet`` / ``fetch_url``) are described in
:doc:`/using/web_research`.

Wrong writable root
-------------------

*Symptom* — an edit is refused although the file plainly exists.

Tools run in the directory the session was launched from, and no flag moves
the workspace: to work on a tree, launch from it.  Which paths are writable —
a registered corpus at its own path, and what ``--single-root``
takes away — is in :doc:`/harness/security_model` (*Roots*).

Where to look next
------------------

.. code-block:: console

   $ ls "${SPEARKA_STATE_DIR:-$HOME/.local/state/spearka}/audit/sessions"

The state directory and its defaults are in :ref:`persistent-state`.

The newest session directory holds ``events.jsonl`` — every tool call in order,
and whether a :term:`standard binding` was set — and ``snapshot.json``, the
conversation the turn ran on. Between them they answer most "why did it do
that?" questions without guesswork.

.. seealso::

   :ref:`Normative answer guards <guards>` · :ref:`Authoritative standards
   <standards>` · :ref:`Configuration reference <configuration>`

Reading a harness failure
=========================

Every :term:`harness` failure surfaces as a ``ToolResult`` whose ``status``
and ``summary`` name what refused: ``denied`` for the policy, ``cancelled``
for a declined confirmation or an interrupted turn, ``timeout`` for the wall
clock — the command's whole process group is then killed.  A command that
ran and failed is ``failed`` with its exit code and output.

What a command may touch is not the harness's to refuse: it runs with the
container's rights (:ref:`isolation`).  ``Permission denied``, ``Read-only
file system`` or an out-of-memory kill come from Docker's options — the
user mapping, a read-only mount, ``--memory`` or ``--pids-limit`` — and are
changed through the ``SPEARKA_DOCKER_*`` variables (:doc:`/using/configuration`).

Cleaning up after an interrupted session
========================================

A command leads a process group of its own.  A supervisor killed in the
middle of one can leave that group running; find it by its working
directory or command line and kill the group:

.. code-block:: console

   $ ps -eo pid,pgid,args | grep <command>
   $ kill -- -<pgid>

In a container, ``docker stop`` ends every process at once.

Logs and audit
==============

The paths below are relative to the state directory
(:ref:`persistent-state`).

Server log
   Server-side: model load, context, slot activity.  In the journal
   (``sudo journalctl -u spearka-inference``), or in the file the unit was
   rendered with ``--log``.

``audit/tool-actions.jsonl``
   One record per mutating tool attempt.  Metadata only — no file contents, no
   command output, no environment values.  This is the file to read to answer
   "what did the assistant change", and it is intentionally useless for
   answering "what was in it".

``history*.json``
   Conversation transcripts, per project.

Runtime tracing
---------------

Tracing is **disabled by default**.  Enable provider-neutral JSONL traces for a
benchmark run with:

.. code-block:: console

   $ spearka-chat --trace                  # or SPEARKA_TRACE=1

Events are appended to ``audit/runtime-trace.jsonl``; ``--trace-file``
(``SPEARKA_TRACE_FILE``) chooses another location.  Traces record timing, counts, provider and model
identifiers, normalized outcomes and safe tool metadata.  They do **not** record
raw prompts, model responses, command strings, tool content, query or note
values, environment variables, or authorization data.  Workspace-relative file
paths and tool argument *names* are kept, because without them a trace cannot
be used to debug or to analyse a benchmark run.

Known environment quirks
========================

.. list-table::
   :header-rows: 1
   :widths: 32 68

   * - Symptom
     - Explanation
   * - ``Permission denied`` or ``Read-only file system`` writing outside
       the project
     - Expected in the container: commands run as the user, without any
       capability, and the image is not the place to write; the project
       trees, the state volume and ``/tmp`` are (:ref:`isolation`).
   * - Suspend breaks a running CUDA job
     - unrelated to the harness: do not let the machine suspend during a
       fine-tuning run.

Training-data capture and what it records are described in
:doc:`/model/training`.
