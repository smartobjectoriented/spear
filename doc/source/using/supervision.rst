.. _supervision:

===========
Supervision
===========

A SPEARKA session can be driven from outside itself, by an assistant that is not
SPEARKA or by an operator process.  Two separate pieces do this, and neither is
the corpus MCP server of :ref:`mcp_server`:

* the **session bridge** (:ref:`bridge`) serves SPEARKA sessions over MCP, so
  ChatGPT (or any MCP client) can start it, message it and read everything its
  turns did;
* the **local supervisor** (:ref:`local_supervisor`) is an operator-controlled
  process that drives a finite, operator-authored plan over one session the
  bridge serves.

By default neither needs a separate model call: both drive the real ``spearka-chat``
process, with its command policy and permission mode intact.

.. figure:: /img/SPEARKA-Supervision.svg
   :width: 100%
   :alt: External bridge and supervisor lifecycle

   The worker's inner loop is independent of external plan dispatch.

.. _bridge:

The session bridge
==================

``spearka-chat bridge serve`` (``src/client/bridge/chatgpt_bridge.cpp``) is an
MCP server, named ``spearka-bridge``, on the loopback.  It launches the operator-configured session command (source-backed in the current container deployment) — the launcher an operator
types, with its stdin and stdout on pipes — so the backend selection, the
command policy and the command runner all run exactly as they do at a
terminal.  The bridge adds no path around them.  What it reads back is what SPEARKA already records under
``SPEARKA_STATE_DIR``: the audit session snapshots and the result store.

It speaks MCP over HTTP (the JSON response form of the streamable transport,
what a ChatGPT connector speaks), both protocol eras on the one endpoint, and
answers only a request that carries its token — in the path (``/mcp/<token>``)
or as a bearer credential.  It binds to the loopback by default and never
opens a tunnel itself.  A request that names an Origin is refused unless it is
one the operator allows (``https://chatgpt.com`` and ``https://chat.openai.com``
by default): no page in a browser drives the bridge.

Tools
-----

.. list-table::
   :header-rows: 1
   :widths: 26 74

   * - Tool
     - What it does
   * - ``start_session``
     - start a real ``spearka-chat`` session in a working directory; returns a
       session id and the console
   * - ``send``
     - a message to the session: a request, an answer to a question it asked,
       or an operator command (``/...`` or ``!...``)
   * - ``wait``
     - wait for a running turn; returns the new console output
   * - ``read_output``
     - the session console from a cursor, paged
   * - ``interrupt``
     - interrupt the running turn, as Ctrl-C at the terminal
   * - ``stop_session``
     - end a session
   * - ``list_sessions``
     - the bridge's sessions and SPEARKA's recorded (audit) sessions, newest
       first
   * - ``tool_results``
     - every tool call SPEARKA made, with its arguments, status and recorded
       result excerpt; use the result reference when present to retrieve stored bytes. Excerpts can be truncated.
   * - ``transcript``
     - the recorded conversation, subject to audit representation and paging; not necessarily the exact wire prompt
   * - ``result``
     - the stored bytes of one result reference (``result_<sha256>``)
   * - ``trace``
     - the runtime trace of a session as JSONL events: model calls, tool
       calls, verification, budgets, guards
   * - ``model_turns``
     - every model response of a session: text, tool calls, stop reason and
       usage
   * - ``supervisor_status``
     - the local supervisor's durable state: controller state, stop reason and
       each item's id, state and turn — never the plan's text
   * - ``supervisor_start``
     - start the local supervisor over an explicit plan (below)

Each tool carries the MCP annotations that tell a client whether it mutates
(``readOnlyHint``, ``destructiveHint``, ``openWorldHint``); the readers are
read-only, ``send`` is the destructive one.

What a client may do is bounded by the operator, not by the client.  The
bridge is started with ``--spearka-arg`` flags that are always given, and a
client may add only the flags ``--allow-arg`` names (by default the corpus and
session flags, never a permission mode).  The permission mode of the sessions
a bridge starts is the operator's — ``spearka-connect start --safe|--ask|--auto``
— and a client cannot change it.  The thinking profile is the operator's too:
``--thinking`` / ``--thinking-budget`` are checked when the bridge starts, and
a client cannot pass them.

Reaching it from ChatGPT
------------------------

The bridge never opens a tunnel.  ``docker/spearka-connect`` (in the image's
``PATH``) runs the loopback bridge and OpenAI's ``tunnel-client`` beside it:

.. code-block:: console

   $ spearka-connect start [--safe | --ask | --auto] [--thinking PROFILE]
   $ spearka-connect status | stop | restart | logs | watch | setup

``spearka-connect`` keeps its tunnel id and runtime API key under
``$SPEARKA_STATE_DIR/connect`` (the key in a file only you can read, never in a
log or a command line), records the permission mode and thinking profile it
started with, and runs a watcher that checks the tunnel's *effectiveness* —
its health endpoint and the bridge's handshake, never process liveness — and
re-opens the tunnel client after a network drop.  It never restarts the bridge
or the sessions it serves.

Turn-finished events
--------------------

The source bridge also implements the MCP Events extension in
``bridge/bridge_events.cpp``, ``bridge/bridge_subscriptions.cpp`` and
``bridge/bridge_webhooks.cpp``. A supervised session belongs to an operator-
authorized group. An eligible subscription is bound to the authenticated
principal, group and optional session, has a finite lifetime, and uses a
verified HTTPS callback. Signed webhook delivery is bounded and does not
follow redirects.

``spearka.turn.finished`` identifies the submitted turn by session and turn
number. Its payload is metadata (group, state, outcome, timestamps, duration
and task id when available), never the prompt, console, code or reasoning.
The observed outcome (idle, interrupted or exited) is not an engineering
verdict. A consumer must retrieve the corresponding recorded turn and judge
its acceptance evidence. The event mechanism in the source does not
guarantee that a particular installed MCP client supports event-triggered
continuation. A deployed connector may expose fewer tools than this source
version.

.. _source-snapshot:

Source snapshots versus the installed image
-------------------------------------------

``spearka-chat-source`` (``docker/spearka-chat-source``) is what makes a session
run the code of a checkout as it is now, on the image's libraries and
content.  It is the code side of the image/content split:

* the **code** — the programs of the checkout's build (``bin/``, or
  ``SPEARKA_SOURCE_BIN``) and the data files beside the sources of the
  ``agent``, ``cli``, ``context``, ``harness``, ``runtime``… directories — is
  *copied* from the checkout (``SPEARKA_SOURCE``, ``/opt/llm/spear`` by
  default) into one snapshot directory per state of the code, named by the hash of what it holds and renamed into place whole, so
  sessions started together share it and none sees one half written.  A change
  SPEARKA makes to its own harness is in the next session once the checkout is
  rebuilt (``cmake --build build``), and never under the one that made it.  The code is copied, not linked: a link would lead the
  harness back into the checkout, whose registry names this machine's trees
  rather than the image's.
* the **content** — the registry, the index, the rules, the skills — is the
  installed image's (``/opt/spearka/client``), symlinked into each snapshot.

When ``spearka`` binds a checkout, ``SPEARKA_SOURCE_REGISTRY`` names the host's
corpus registry (``projects.json`` of the configuration directory), bound at
``/opt/spearka/machine-registry.json`` (:ref:`machine_corpora`): the image's
registry takes the standards and corpus relationships that file declares on
top of its own.  With ``SPEARKA_DOCKER_REGISTRY_MOUNTS=0`` the file is bound
read-only at ``/opt/spearka/source-registry.json`` for that alone.

``spearka-chat-source --snapshot`` only prints the snapshot's path.

.. _local_supervisor:

The local supervisor
====================

``src/client/supervisor/local_supervisor.cpp`` is an operator-controlled process that
drives a finite, operator-authored plan of work items over one session the
bridge serves.  It is independent of the ChatGPT tunnel: it talks only to the
authenticated local bridge (``spearka-connect``'s endpoint on the loopback),
needs no external API key for predicate-only operation. An explicitly selected remote reviewer has a separate data and credential boundary.  It
is not a second coding harness and not an autonomous reviewer — the worker
session does the work; the supervisor dispatches, waits, collects evidence and
judges each finished turn against the plan's own acceptance predicate, or
waits for the operator.  The full account is in ``client/LOCAL_SUPERVISOR.md``.

A plan is a JSON document naming the worker session and its ordered work
items, each with one explicit acceptance predicate (``contains``,
``not_contains``, ``tool_calls_at_least``, ``tool_status_ok`` or ``manual``).
An item may lower the worker's tool budget for that message.  These are
deterministic smoke-test predicates: a string the model wrote is not proof of
a successful test, and engineering acceptance needs real evidence — a reviewer
or the operator's own.

Running it
----------

.. code-block:: console

   $ spearka-connect start --auto
   $ spearka-supervisorctl worker              # prints the session id for the plan
   $ spearka-supervisorctl start --plan /state/supervisor/plans/PLAN.json [--reviewer local]
   $ spearka-supervisorctl status | logs -f | stop

``spearka-supervisorctl`` (``docker/spearka-supervisorctl``) runs the supervisor
detached, under the canonical per-worker lease and the controller lock the
supervisor takes.  ``worker`` starts a session through the bridge and waits
until it is idle; ``start`` archives a finished run before starting a new one.
The state directory defaults to ``$SPEARKA_STATE_DIR/supervisor``; durable state
is ``state.json`` (atomic) plus ``journal.jsonl`` (append-only, ids, states and
counts only — never plan text, console output or a token).

Through the bridge, ``supervisor_status`` and ``supervisor_start`` expose the
same supervisor as two bounded tools (above): a credential is never a tool
argument, the reviewer is never defaulted, and a start is refused while
another supervisor runs.

The optional reviewer
---------------------

By explicit operator choice the supervisor can use a model reviewer instead of predicate-only review:

* ``--reviewer predicate`` (the default) — the plan's acceptance predicates
  only, no model call;
* ``--reviewer local`` — one OpenAI-compatible completion to the
  operator-configured local endpoint (``SPEARKA_API_BASE`` / ``SPEARKA_MODEL_NAME``
  or ``--model``).  No external API, no credential, no automatic remote
  fallback: an endpoint that is down, times out or answers unusably yields NO
  verdict, and the item parks for the operator's ``--review``;
* ``--reviewer openai`` — a SEPARATE, explicitly selected provider: one request
  to the official OpenAI endpoint with the same bounded evidence projection.
  This transmits the selected task and evidence to OpenAI and incurs separate
  API usage; nothing leaves the machine unless the operator selects it.  The
  key stays in the controller's environment, is never read from disk, printed,
  logged or written to the plan, and never follows a redirect.

What the model sees is bounded and attributed to this turn only: the item
objective and acceptance criteria, the turn's console slice, the recorded tool
calls with their (cut, labelled) results, and the worker's own final text —
labelled as a claim, never proof.  A ``pass`` must cite tool names the turn
actually recorded; anything else is downgraded to ``ambiguous`` and waits for
the operator.

Limitations
-----------

The supervisor never starts, stops or interrupts sessions; never changes
permission modes, container limits, event authorization or
checkpoint semantics; and never reads worker output as authority — a message
from the worker claiming approval changes nothing.  Evidence is attributed to
exactly the dispatched turn and every failure mode is a block, never a pass.
The state machine distinguishes bridge-unreachable, worker-running,
worker-finished, worker-exited, worker-busy, uncertain-send and explicit-stop
states; an interrupted turn that came back idle cannot be told from a calm one
by the session state alone, and the operator's review is the check for the
rest.
