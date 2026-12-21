.. _usage:

============
spearka-chat
============

This page is the day-to-day surface: the commands outside the chat, the
commands inside it, where the assistant's knowledge comes from and on what
delay it changes, and the guards that will interrupt you.

The corpus is the unit
======================

Everything is a **corpus**: a working tree with its own retrieval index
and conversation history.  A corpus declares what it does — ``indexer:
buildsystem`` selects the curated BitBake/Yocto walk, ``autoindex`` builds a
missing index on sight, ``prompt_file`` gives it a domain prompt, ``collection``
names an existing index instead of deriving one from the path.  ``kind`` is a
free-form label and changes nothing.  Any other tree gets the generic indexer
and a collection derived from its path.

The active corpus is auto-detected from the current directory; otherwise a
picker lists them.  Launching in an unregistered multi-component workspace
offers to split it into one corpus per large sub-tree, so that a huge upstream
tree never dilutes the index.  :doc:`/using/projects` is the full account.

Permission modes
================

One permission mode is always in force: ``--safe`` (the default, read-only),
``--ask`` (each mutation and command confirmed) or ``--auto`` (no
confirmation), and ``--no-network`` takes the network away from any of them.
What each mode allows, and where writes may land, is
:doc:`/harness/security_model`; the flags and their aliases are listed in
:ref:`configuration`.

Command line
============

.. list-table::
   :header-rows: 1
   :widths: 42 58

   * - Command
     - Purpose
   * - ``spearka-chat``
     - the assistant; uses the corpus containing the current directory, else
       an ad-hoc one on it
   * - ``spearka-chat --corpus <name>``
     - open a registered corpus by name (aliases ``--project``,
       ``--checkout``)
   * - ``spearka-chat --here``
     - ad-hoc, on the current directory
   * - ``spearka-chat --with <name>`` / ``--without <name>``
     - federate an extra corpus into this session, or drop one that would be
       attached
   * - ``spearka-chat --ask`` / ``--auto`` / ``--safe``
     - the permission mode, as above
   * - ``spearka-chat --no-network``
     - no network in any mode
   * - ``spearka-chat --local`` / ``--remote`` / ``--reds``
     - which backend to talk to; without one, an interactive launch shows a
       picker and preselects the last choice. ``--pod`` is an alias of
       ``--remote``
   * - ``spearka-chat --remote --pod-host H --pod-port P``
     - point at a remote pod without editing ``local.conf``
   * - ``spearka-chat --provider anthropic --model <id>``
     - use the Anthropic API instead of an OpenAI-compatible endpoint; it
       answers normative and general questions, and does not drive the coding
       core
   * - ``spearka-chat --ctx 65536 --temp 0.1 …``
     - session settings, each also an environment variable; ``--help`` lists
       them all and the flag wins
   * - ``spearka-chat --fresh``
     - start without this corpus's stored conversation, and leave it stored
   * - ``spearka-chat --record FILE`` / ``--replay FILE``
     - write down every model turn, or answer from a recording while the
       tools, files and gates still run for real
   * - ``spearka-chat corpus list|add|rm|scan|where``
     - manage the corpus registry (``/corpus`` in the chat)
   * - ``spearka-chat corpus reindex [NAME…]``
     - rebuild the index of registered corpora from a shell, as ``/reindex``
       does
   * - ``spearka-chat corpus index-dir [dir] [--max-files N] [--exclude D]``
     - index any tree
   * - ``spearka-chat corpus status``
     - the active embedder and every collection of the index
   * - ``spearka-chat <group> --help``
     - the commands of a group (``corpus``, ``eval``, ``setup``,
       ``standard``, ``supervisor``, ``training``, ``bridge``, ``claude``);
       ``spearka-chat <group> <command> --help`` describes one

.. note::

   Tools always run in the **current directory**, whatever corpus is
   attached. To work on another tree, ``cd`` into it — no flag relocates the
   workspace. See :doc:`/using/projects`.

``spearka-chat corpus scan <workspace>`` splits a multi-component tree into
per-component corpora by file count; the chat offers the same split
automatically when you open such a workspace.  The command-line tool and the
in-chat ``/corpus`` are one implementation — same registry, same walk.

:ref:`entry-points` documents each executable in more detail.

In-chat reference
=================

Direct tools, no model in the loop:

   ``!read`` ``!ls`` ``!grep`` ``!find`` ``!edit`` ``!cp`` ``!run`` ``!web``

Local operator shell
--------------------

A real interactive terminal (both input and output are TTYs, with no
bridge session marker) can run explicit shell commands directly in the
container's Bash, without a model turn or the agent's policy:

.. code-block:: bash

   !cp "source file.bin" destination.bin
   !run ls -la /tmp
   !mkdir -p results

``!run``, ``!sh``, ``!exec``, ``!cp`` and otherwise unrecognised
literal bang commands use this local route. Existing specialised commands
(``!read``, ``!ls``, ``!grep``, ``!find``, ``!edit``, ``!web``,
``!gitlab``, ``!github``) retain their tool semantics.

``!gitlab`` reaches the whole GitLab API with the operator's token
(``client/GITLAB.md``): ``!gitlab pages``, ``!gitlab pipeline [ref]`` and
``!gitlab log <job-id>`` are reports, ``!gitlab GET|POST|PUT|PATCH|DELETE
<path> [json]`` is one REST call (``!gitlab GET projects/:id/pages``) and
``!gitlab graphql <document>`` one GraphQL document.  They run through the
model's ``gitlab_*`` tools: a write is asked once in ``SAFE`` and ``ASK``
mode and granted in ``AUTO`` mode.

``!github status|checks|merge <number> [full-40-hex-sha]`` drives the same
gates as the model's ``github_mr_status`` and ``github_mr_merge`` tools:
typing the command bypasses no capability check, and ``ASK`` mode still
asks for confirmation.  Unlike ``!gitlab merge`` there is no CI-exception
argument: CI is never bypassed for GitHub.

.. warning::

   Local shell commands have the container user's normal permissions,
   including writes to mounted checkouts. They are outside the agent's
   SAFE/ASK/AUTO and network policy, checkpoints and undo. The command
   and its output are not added to the model conversation. Each command
   starts in the launch workspace; shell state such as ``cd`` does not
   persist between commands.

Remote and piped sessions
-------------------------

MCP bridge sessions (including the local supervisor) and non-interactive
input never select the direct shell. Their ``!cp`` and ``!run`` go through
the agent's policy and audit, as do all model-generated terminal calls. A copy needs filesystem read
and workspace write: AUTO permits it, ASK requires approval, SAFE refuses
it. Explicit removal or backup/rename options remain refused in this
route. No generic bang-command fallback is provided to remote input.

Importing a host file
---------------------

The local shell is inside Docker, not the laptop's Bash. To expose a
specific file from the laptop, launch the container on the host with
the checkout's updated launcher:

.. code-block:: bash

   spearka --import-file "$HOME/Downloads/example.png"

Then, in the container, start ``spearka-chat-source`` (or the rebuilt
``spearka-chat``) and copy the file:

.. code-block:: bash

   !cp /imports/example.png ./doc/source/img/example.png

The import is a read-only Docker bind of that one file, not a mount of
the whole home directory. The option is repeatable; basenames must be
distinct. Select only files intended to be accessible to SPEARKA. A remote
AUTO session can read the imported file by absolute path under its
normal host-read policy. No remote host-shell execution is introduced.
A running container must be relaunched to add an import.

Session commands:

   ``/search <q>`` ``/cd`` ``/reindex`` ``/corpus`` ``/history``
   ``/skills`` ``/rules`` ``/undo`` ``/clear`` (``/new``) ``/session`` ``/tools``
   ``/model`` (``/switch``)

``/cd [DIR]``
   Move the session's corpus — index, history, workspace knowledge, rules — to
   a directory inside the launch directory; ``/cd`` alone returns to it.  The
   tools stay in the launch directory.  A lone ``!cd DIR`` does the same
   (:doc:`/using/projects`).

``/model`` (or ``/switch``)
   Change backend or model without leaving the session.

``/clear`` (or ``/new``)
   Start a fresh conversation. The corpus, its :term:`workspace knowledge` and its index
   are unaffected; only the conversation is dropped, from the store as well. To
   start one session without it and keep it for later, launch with ``--fresh``.

``/session [list|new <name>|switch <name>|rm <name>]``
   Named conversations on the same corpus. Each keeps its own history beside
   the default one, so a second line of work does not overwrite the first.
   ``spearka-chat --session <name>`` opens one from the start, and
   ``switch default`` returns to the unnamed one. A conversation is open in
   one spearka-chat at a time: a second process, in another terminal or another
   container on the same state directory, is refused it and told to pick
   another, which is how two sessions run side by side on one tree. A switch
   drops what the previous answer engaged, as ``/clear`` does. Training
   episodes record the conversation's name in their provenance.

``/corpus [list|add|rm|scan]``
   The registry, without leaving the session.  Registering does not switch
   corpus (``spearka-chat --corpus <name>`` does), but a tree registered inside
   another is excluded from it at the next ``/reindex`` — which is the usual
   reason to register one.

``/remember <fact>``
   Record a fact about *this* workspace, as ``/knowledge add`` does with its
   defaults (:ref:`knowledge`).

``/recall <rule>``
   Add a working rule for *every* corpus; with no argument, list them
   (:ref:`learning_layers`).

``/knowledge [add|list|show|accept|amend|revoke|check|export|purge|migrate-remember]``
   Manage this workspace's recorded knowledge (:ref:`knowledge`).

``/forget <regex>``
   Prune the history-search index.  The archive file itself is kept.

``/good`` / ``/bad``
   Save the last exchange as a fine-tuning sample, or log a bad one.  Bad ones
   are never trained on.  See :doc:`/model/training`.

``/fix <answer>`` / ``/fix @<file>``
   Correct the last answer: the correction replaces it in the history, and it
   becomes a training target and, against the answer given, a preference
   pair.  See :doc:`/model/training`.

Operator commands
-----------------

These two are typed in the session and are **never reachable by the model**.
The agent cannot rebind the document it is being held to, nor drive the
fine-tuning machinery.

``/standard [status|list|use|ingest|verify]``
   Ingest a specification, bind one, inspect the binding. The binding decides
   how normative answers are grounded and is shared by every session on the
   machine, so check it before trusting one: ``/standard status``. See
   :doc:`/reasoning/standards`.

``/finetune``
   The fine-tuning :term:`control plane`. See :doc:`/model/training`.

Multi-line paste is supported; ``ctrl+c`` interrupts generation; ``Enter``
confirms tool prompts; arrows, ``Home``/``End`` and ``ctrl+r`` come from
readline. ``quit``, ``exit`` or ``q`` ends the session.

In an interactive terminal, each submitted prompt has a blue-background
**YOU** heading and highlighted input, including multiline pastes. The
**SPEARKA** heading is green; normal tool activity is muted and the answer
uses the terminal's normal text color. Readline editing and history are
unchanged. The new headings fall back to plain text for ``NO_COLOR`` or
``TERM=dumb``. Piped sessions and the ChatGPT bridge retain their original
prompt marker and output format.

Web access
==========

Four routes reach the network, and all of them disappear under
``--no-network``:

#. Freshness questions ("latest version of …") auto-trigger a search before
   the model sees the turn; results and sources are shown.
#. Explicit phrasings ("search the internet for …") auto-trigger the same way.
#. ``!web <query>`` — manual.
#. The model's own ``search_internet`` and ``fetch_url`` tool calls.

``search_internet`` finds pages and ``fetch_url`` reads one — HTML, PDF or
plain text.  Both run in the chat process rather than in
the shell, so reading works even in safe mode; but ``fetch_url`` is
http/https only and refuses any host resolving to a private, loopback or
link-local address.  It reaches the internet, not the LAN the assistant happens
to sit on.  A long PDF comes back in slices, and the result names the ``pages``
range that continues it.  The coding-core fetch is read-only. The legacy registered tool may accept ``save_as=<path>`` for a separately authorized, complete download.  The
provider selection (Brave when ``SPEARKA_BRAVE_API_KEY`` is configured, the
keyless DDGS backends otherwise) and the evidence limitations are described in
:doc:`/using/web_research`; from the :term:`harness` side, in :ref:`the-web-pair`.

Browser Use
===========

In a container started by ``spearka`` (:ref:`container_run`), SPEARKA can drive
your own Chrome through the SPEARKA Chrome extension: read and act on pages,
list and manage tabs, bookmarks, downloads and site settings.  The image
carries the browser stack; the launcher copies the extension to
``~/.local/share/spearka-chrome/extension``, which you load once, unpacked, from
``chrome://extensions`` (the launcher says when it changed and must be
reloaded).  On the first browser action of a session the launcher opens
SPEARKA Chrome's connect page — starting Chrome if needed — and SPEARKA waits
until you choose the tabs and click *Allow*; the approval lasts until Chrome
closes.  When automatic pairing is unavailable, an interactive ``spearka-chat``
prints a one-use pairing address to paste into the extension; never paste it
into the chat.  The browser tools exist in ``--ask`` and ``--auto`` only,
never in ``--safe`` or with ``--no-network``; ``--ask`` confirms every action
that is not a read.  A tab SPEARKA controls is framed in green, and Chrome is
handed back after each turn.  :ref:`browser` covers the extension and its
security boundary.

What the assistant learns
=========================

Workspace knowledge, learned rules, skills, rules, the tool guide, the
retrieval corpus and the history search each take effect on their own clock;
:ref:`learning_layers` lists them and says which to use for what.

The base model
==============

Two behaviours of the base model are worth knowing before you judge the
harness by them:

* Qwen4 models have a **thinking mode**.  The chat disables it through
  ``chat_template_kwargs.enable_thinking=false``; leaving it off is deliberate,
  since here it only burns tokens.
* The model *uses* the workspace knowledge it is shown but verbally **denies
  having a memory** when asked.  That is a pretraining reflex: judge it by
  behaviour, not by its self-description.  If a bad answer lands in history, ``/undo`` it — the model
  imitates its own past answers.

What a turn is allowed to do
============================

Which :term:`request class` a turn falls into decides which path runs it
(:doc:`/reasoning/index`): an implementation request runs on the :term:`coding core`
behind :term:`SpearkaHost` (in a standard-bound session, on the normative
runtime's change workflow, :doc:`/reasoning/workflow`), a
question about a bound standard on the :term:`normative runtime`,
and a change that must satisfy the standard through the :term:`MIXED` orchestration.
On every path:

* the permission mode decides whether anything is written or run at all
  (:doc:`/harness/security_model`);
* writes must resolve inside authorized roots; eligible outside reads are read-only and credentials are protected. A shell
  command is held to the same write scope as the file tools;
* generated files and snapshot or third-party copies are never written;
* a push to a remote, or any other write to one, is refused in ``--safe``,
  confirmed in ``--ask`` and granted in ``--auto``, and ``--no-network``
  removes it; a GitLab API write (``gitlab_api``, ``gitlab_graphql``) is
  asked once in ``--safe`` too; merging a pull or merge request goes through
  its own gated adapter (``!github merge``, ``!gitlab merge``)
  (:doc:`/harness/security_model`);
* every mutation is checkpointed (the file's earlier content is kept under the
  state directory) and recorded in the audit trail;
* a turn that keeps repeating a refused operation is stopped by the refusal
  breaker (:doc:`/harness/tool_harness`);
* one model response, and the rounds and tool calls of a turn, are bounded
  (:ref:`configuration`);
* the verdict at the end is computed from what the tools did, not from what
  the model says it did (:doc:`/reasoning/evidence`).

The authorization rules are :doc:`/harness/security_model`; the isolation
behind them is the container's (:ref:`isolation`), and a native session has
none.
