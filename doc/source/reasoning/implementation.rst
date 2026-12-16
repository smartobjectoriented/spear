.. _implementation_mode:

Implementation mode
###################

A request to change, build or inspect a working tree — with no standard
engaged — is an **IMPLEMENTATION** request. It runs on the **coding core**, a
standalone agentic loop, behind **SpearHost**, the :term:`control plane` that decides
what each of its calls may do and records what each one did. Without a
standard engaged, requests that name no subject at all (**GENERAL**) take the
same path.

.. code-block:: text

   request ──► coding core ──► SpearHost ──► sandbox / workspace
                   ▲               │
                   └── results ◄───┴──► canonical execution evidence
                                               │
                                               ▼
                                implementation evidence (the verdict)

The split is the point. The :term:`coding core` decides *what to try next*; it does not
decide whether it may, and it does not decide whether it succeeded. :term:`SpearHost`
holds the first, and the evidence plane (:ref:`evidence_verdicts`) holds the
second.

The coding core
***************

The coding core is a conventional tool-calling loop: the model reads, searches,
edits and runs commands until it answers. The admitted surface starts with
six filesystem and terminal tools, and may add two Web tools and two browser
tools:

.. list-table::
   :header-rows: 1
   :widths: 22 30 48

   * - Tool
     - Arguments
     - What it does
   * - ``read_file``
     - ``path``, ``offset`` (1), ``limit`` (500)
     - a numbered window of a file; a binary file is described, not dumped
   * - ``search_files``
     - ``pattern``, ``target`` (``content`` or ``files``), ``path``,
       ``file_glob``, ``limit``, ``offset``, ``output_mode``, ``context``
     - search file contents or file names, ripgrep-backed
   * - ``patch``
     - ``path``, ``old_string``, ``new_string``, ``replace_all``
     - replace an exact (or whitespace-tolerant) occurrence; ambiguity is
       refused rather than guessed
   * - ``write_file``
     - ``path``, ``content``
     - create or overwrite a file
   * - ``delete_file``
     - ``path``, ``reason``
     - delete one file or one symbolic link — the link itself, never what it
       points at
   * - ``terminal``
     - ``command``, ``timeout`` (180 s, at most 600 s), ``workdir``
     - run a shell command in the sandbox; output is capped at 50 000
       characters
   * - ``search_internet``
     - ``query``
     - native public search; returns source URLs, titles and snippets
   * - ``fetch_url``
     - ``url``, optional ``pages``
     - read a public HTTP(S) page or PDF; bounded extraction
   * - ``browser_list``
     - none
     - the tools of the user's own browser
   * - ``browser_call``
     - ``name``, ``arguments``
     - call one of them

The Web pair follows the session's network setting; the browser pair also
needs the ``browser`` capability, which ``--safe`` never grants, and the
image's browser controller (:ref:`security_model`).
There are no standard tools on an unbound coding turn. Retrieval can supply
context before the loop; it is not a coding-core search-corpus tool.
See :doc:`/using/web_research`.

External capabilities, workspace knowledge and the session's own runtime are
reached through the terminal with the ``spear-capability``,
``spear-knowledge`` and ``spear-status`` host commands, which SpearHost
answers itself rather than running a shell (:doc:`/using/capabilities`,
:doc:`/using/knowledge`).

The loop ends when the model answers without calling a tool, when the round or
tool budget runs out (``--max-tool-rounds``, ``--max-commands``), or when the
prompt reaches half of what the context window leaves after the output
reservation — the loop does not compact; it stops and asks for a summary
instead. Enforced tool guardrails and repeated refusals can end a turn as STALLED. Successful repeated reads and exploration/progress advisories are not in themselves hard stops. See :doc:`/harness/exploration`.

The core sends no sampling parameters, so the server's own sampling applies
and ``--temp`` and ``--max-tokens`` serve the other paths, not this one. Its
output reservation is its own, and every model response it requests is bounded
by ``SPEAR_RESPONSE_MAX_TOKENS`` (:doc:`/using/configuration`), so one runaway
reply cannot consume the turn.

.. note::

   The coding core runs on either backend. Its history is in the
   OpenAI-compatible format; the Anthropic backend sends it natively.

The coding core's request is built from the workspace's own context
(:ref:`projects`) — its rules, project metadata, skills and active
knowledge, and the external capabilities it admits — and, when available, retrieved corpus passages as leads. An implementation turn reads the tree it is changing through its tools. That context is selected deterministically, by workspace and request class,
never by resemblance to the request; nothing scoped to another project reaches
the turn, and every eligible skill is offered (:ref:`context_selection`).

SpearHost — the execution boundary
**********************************

Every call the coding core makes crosses SpearHost, whichever tool made it:

``authorize``
   the session's permission mode (``--safe``, ``--ask``, ``--auto``), read-only
   and advisory turns, the write scope of the request, and the command policy.

``resolve``
   writes and deletes are resolved against authorized roots; eligible host reads and read-only working directories may be admitted under host-read policy. Symbolic links and protected targets are checked.

``write`` / ``delete``
   the protected-target policy (generated output, snapshot and third-party
   copies, git metadata), the confirmation the mode requires, and the
   checkpoint that makes ``/undo`` possible.

``run_command``
   the command policy (what may run, what it may write, whether it may reach
   the network) and the sandbox. ``spear-capability``, ``spear-knowledge`` and
   ``spear-status`` are answered here and never run.

``web`` / ``browser``
   the session's network setting and, for the browser, the ``browser``
   capability.

``after_tool``
   the audit record, the canonical evidence of the call, and the count of
   repeated refusals.

A refusal (a ``denied`` result, :ref:`control_plane`) comes back to the model
as a one-line reason in the coding core's own vocabulary (``refused: …``), so
the model is pointed at a tool it actually has.

Scope: what a turn may change
=============================

**Workspace containment.** Writes are confined to authorized roots; outside reads require host-read policy and exclude protected credential stores. See :ref:`security_model`.

**Write scope.** A request that names a target confines writes to that target
and what genuinely belongs to it; a sibling file of the same family is not
written because it resembles the one asked for.

**Terminal writes are held to the same scope.** A shell command's destinations
— a redirection, the target of ``cp``, ``mv`` or ``install``, an in-place
``sed`` — are judged exactly as a ``write_file`` to the same path would be. A
change the file tools would refuse cannot be made through the terminal instead.

**Protected and generated paths.** Generated output and snapshot or
third-party copies are refused to every tool, the terminal included, with a
pointer to the source to change (:term:`target policy`, :ref:`control_plane`).

**Git metadata.** No tool edits a repository's state: ``.git`` (directory or
file), the git directory a ``.git`` file names, and anything under them are
refused to every tool, and bound read-only by the sandbox under every command
that may write, so a script writing there fails too. A git command run alone
keeps its own repository's records — ``git add``, ``checkout``, ``stash``,
``clean`` work — and nothing else is let in with it.

**Advisory and read-only turns.** A turn that asks only to be told something,
or is told not to change anything, keeps its reading tools and loses every
write — including the terminal's ability to write.

Terminal working directory
==========================

Where a ``terminal`` call runs is decided in this order:

#. an explicit ``workdir`` argument — resolved, when relative, from the
   directory the previous command finished in;
#. otherwise the directory the terminal session last recorded (a ``cd`` in an
   earlier command is remembered, as in an interactive shell);
#. otherwise the workspace root.

An eligible existing outside workdir may be mounted read-only under host-read policy; a missing remembered directory falls back to the workspace root with a notice. Writes remain subject to authorization. Commands
run in the Bubblewrap sandbox (:ref:`sandbox`); network access follows the
session's permission mode (:ref:`security_model`).

Canonical execution evidence
============================

Each call is recorded as structured evidence from the tool's own result —
which files it changed, which command it ran, how that command ended, whether
it was refused or timed out — never from the text the model was shown. The
verdict at the end of the turn (:ref:`evidence_verdicts`) is computed from
this record alone.

One repair after a failed project validation
********************************************

When the coding pass ends and the project's own validation -- its declared or
probed build or test command (:term:`declared and probed commands`) -- then runs
on the final state and fails, the coding core gets exactly one more pass. It is
given that validation as SPEAR ran it: the kind and origin of the command, the
command, its exit status, the bounded output and the source epoch it judged.
Whatever the repair pass leaves is validated again at its own epoch; a failure
then, a validation that could not run, or a repair pass that stopped before
finishing is ``UNVERIFIED``. There is no second repair, and a pass that changes
nothing ends the turn with the same failure. A change is a change whatever made
it: source that a terminal command rewrote (``sed -i``, ``git apply``) starts a
new epoch, which the project validation judges like one written by the file
tools.

The repair is not offered when the validation did not run, nor to a turn
stopped by its budget, a repeated refusal, a truncation or the operator. A
MIXED implementation pass never receives it: MIXED owns its own single repair
and its adjudication (:doc:`/reasoning/mixed`).

Example
*******

A synthetic project; the request names a target and how it will be proved.

.. code-block:: text

   > Fix the off-by-one in ring_next() in src/ring.c, then build it.

     Read     src/ring.c
     Update   src/ring.c
     Terminal make

   ring_next() wrapped at size + 1; it now wraps at size. `make` succeeds.

The turn changed ``src/ring.c`` and ran a build *after* the change, so its
:term:`implementation evidence` is ``VERIFIED``. Had the turn edited the file again
after ``make``, the same answer would be reported ``UNVERIFIED``: the build
proved a tree that no longer exists. :ref:`evidence_verdicts` explains why.

.. seealso::

   :ref:`evidence_verdicts` · :ref:`security_model` · :ref:`tool_harness`
