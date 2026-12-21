.. _tool_harness:

======================
Tool execution harness
======================

``src/client/harness/`` holds the tool execution harness.  Five of its modules are
the security and command-execution substrate: ``tool_primitives.cpp`` (modes,
capabilities, ``ToolResult``), ``safeguards/command_policy.cpp``, and
``execution/workspace.cpp``, ``execution/session_scratch.cpp`` and
``execution/tool_runtime.cpp`` (the command runner and the audit logger).  The others sit above it: the control
plane in front of the coding core (``control_plane.cpp``, ``safeguards/target_policy.cpp``,
``safeguards/refusal_breaker.cpp``, ``host_commands.cpp``); the tool lifecycle
(``tool_registry.cpp``, ``tool_router.cpp``, ``tool_exposure.cpp``,
``tool_selection.cpp``); ``checkpoint.cpp`` and ``safeguards/approval_binding.cpp``;
the external-capability gateway (``capabilities.cpp``, ``capability_gateway.cpp``,
``mcp/mcp_provider.cpp``); and ``web/web_fetch.cpp``.  None includes
``spearka-chat/chat.h``, and the
substrate is testable on its own.

Two tool surfaces
=================

The registry serves two vocabularies, and a turn sees exactly one of them:

**The coding core's filesystem, terminal and native Web tools** (:doc:`/reasoning/implementation`) — on every
request with no standard engaged, and in the implementation pass of a
:term:`MIXED` request (it needs an OpenAI-compatible endpoint). The core reaches
the :term:`harness` through :term:`SpearkaHost` (``control_plane.cpp``), which
calls the same router authorization, workspace resolution, :term:`target
policy`, command policy and command runner described below. External capabilities and
:term:`workspace knowledge` add no tool (:ref:`control_plane`).

**The normative runtime's tools** — the ``standard.*`` tools, the file and
command tools of that runtime, ``search_corpus``, and the web pair — in a
session where a standard is engaged, filtered further by what the turn asks
about: a purely normative question is offered no tool that reaches a working
tree.

The Web pair is shared, with a read-only schema on the coding path. The coding core never sees a normative tool.

Registry identity and execution views
=====================================

A registered tool is identified internally by the pair ``(name, toolset)``.
The name is the model-visible function name; the toolset is an internal
execution namespace carried by ``ToolSpec`` and is never sent to the model.
The default toolset preserves existing callers. Two views may therefore
register the same function name with different handlers without colliding.
``get()``, ``handler()``, ``list_specs()`` and model-definition rendering
select one exact toolset; lookup never falls back to another namespace.

The coding view selects its declarations from the ``coding`` toolset;
the normative/native view continues to select ``default``. This is where
same-name contracts such as native and Hermes-shaped ``write_file`` remain
distinct. ``coding_host`` asks ``ToolRouter.authorize(..., toolset="coding")``
to apply the same role, scope, mode and mutation gates to the coding schema.

For shared names, the coding registry retains the native validation schema
while ``ToolExposurePolicy`` projects the Hermes-compatible model schema.
This keeps validation-only policy fields (for example ``scope_reason`` or
the legacy Web ``save_as``) available to the gate without changing what the
coding model is offered.

Execution is intentionally still performed by ``agent/dispatch.cpp`` and its
Hermes-compatible handlers. That path produces ``ToolRecord`` with the exact
arguments, command, observed effects and result text consumed by evidence,
training and replay. Moving execution itself behind ``ToolRouter::execute()``
requires a separate result-contract migration; it is not implied by the
registry and authorization change.

.. _command-handlers:

Command handlers
================

A ``COMMAND`` spec may carry a registered handler. When it does, the handler
is the execution path, exactly as for every other tool category; the router
invokes it and produces the envelope. When no handler is registered, the
command crosses the caller-owned security boundary (``command_executor``),
and its absence is a denial.

This prepares the seam for a router-executed terminal: the coding toolset's
``terminal`` tool will carry a real handler when execution moves behind the
router (today it is registered with the ``core_only`` guard, which refuses
outside the agent core), while the native ``bash`` tool registers no handler
and continues to use the boundary. The default toolset and the native bash
path are unchanged. The policy gate still owns the security boundary: scope
refusals, execution mode denials and target protections stop a command
before it reaches either the handler or the executor.

The live coding dispatch path, ``agent/dispatch.cpp``, remains authoritative
for command execution, preflight ordering, repeat policy and results.
Coding specs reserve a 120k-character model/result budget (above the current
Hermes tool output caps) and do not store large outputs by reference, so a
result keeps the exact string shown to the model.

.. _host-execution-port:

The optional host execution port
================================

``dispatch_execute()`` accepts one further, prepared capability: a host that
overrides ``execute_tool_hook()`` (``has_execute_tool()`` in
``agent/host.h`` says so) owns the whole call -- authorization, execution and the
``ToolRecord`` it returns -- and the dispatcher delegates to it instead of
the authorize-then-handler path, then applies the error cap and
``after_tool`` exactly once as before. ``SpearkaHost`` carries the port as an
optional constructor callback; a host constructed without one does not
expose it, so ``dispatch_execute()`` finds nothing and the legacy path runs
unchanged.

The port is a **migration seam, not active**: nothing wires the callback to
``ToolRouter`` yet, and no live host supplies it. It is deliberately not
part of the ``Host`` protocol, so no fake or test host is forced to grow the
method; the router's command and repeat behaviour are untouched.

.. _the-web-pair:

The web pair
============

``search_internet`` finds pages; ``fetch_url`` reads one. The coding-core schema accepts only url and pages; the legacy registered tool can also save a file with separately authorized save_as.  Both run in the chat process rather than the shell, so
reading works in ``SAFE``; saving is a mutation and takes the ordinary write
authorization.  A long PDF comes back in slices and each names the ``pages``
range that continues it — told only that the answer was truncated, a model
re-fetches the same url.

On the coding path their exposure follows network availability and the admitted role, not a vocabulary guess: a tool the model cannot see is one it narrates instead of using.
The provider selection (Brave with ``SPEARKA_BRAVE_API_KEY``, the keyless DDGS
backends otherwise), the ``fetch_url`` boundary (http/https only, public
addresses re-checked at every redirect) and the evidence limitations are in
:doc:`/using/web_research`.

The browser pair
================

``browser_list`` and ``browser_call`` drive the user's own Chrome through
SPEARKA Chrome (:ref:`browser`).  They are offered to the main role on the
coding path when the session holds the ``browser`` capability and the image's
embedded browser is intact — the session's configuration decides, never the
wording of the request.  ``browser_call`` runs one tool that ``browser_list``
listed, its arguments checked against that listing; a call that changes the
browser is confirmed in ``ASK``.

The editor
==========

``editor`` acts in the operator's VS Code (:ref:`vscode_acts`).  It is offered
to the main role when the program that shows the session said that it is an
editor (:ref:`events`).  Its actions on the machine leave the container, so the
extension applies the permission mode, not ``spearka-chat``; a turn that must
change nothing is held to the actions that read or show.


.. figure:: /img/SPEARKA-Harness.svg
   :width: 100%
   :alt: Tool execution harness architecture

   The control plane in front of the coding core, and the three layers of the
   substrate: what may run, where it runs, how it is confined.

The control plane and three layers
==================================

A coding-core call first crosses the control plane, SpearkaHost
(:ref:`control_plane`): workspace resolution, the router's hard gates and the
target policy, and the host commands it answers itself.  Below it, the
substrate is organised as three layers with a one-way dependency: the decision
layer never knows how confinement works, and the execution layer never knows
why a command was allowed.

Decision layer — *what may run at all*
--------------------------------------

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Type
     - Role
   * - ``ExecutionMode``
     - ``SAFE`` · ``ASK`` · ``AUTO``.
   * - ``CapabilityPolicy``
     - Immutable per-mode capability set.  ``for_mode()`` is the only way to
       ask what a mode grants.
   * - ``CommandPolicy::classify()``
     - Classifies a command into a ``CommandAssessment``:
       ``READ_ONLY``, ``WORKSPACE_MUTATING``, ``SHELL_COMPLEX`` or
       ``DANGEROUS``.  The read-only programs are an allowlist, which a
       deployment extends with its own observers through
       ``SPEARKA_OBSERVE_COMMANDS``: programs that read the workspace and write
       only under ``$TMPDIR``, such as a build-system query or an emulator
       that runs a test program.  They then run in ``SAFE`` like ``grep``, so
       the model can observe a result instead of deducing it.  Every git
       command is classified, never refused: by what it touches, read,
       worktree, network or remote (:doc:`/harness/security_model`).
   * - ``CommandPolicy::authorize()`` → ``AuthorizationResult``
     - The outcome: the granted capabilities, or a terminal ``denied`` /
       ``cancelled`` result; in ``ASK`` the confirmation is asked here.

Boundary layer — *where it runs*
--------------------------------

``Workspace``
   A canonical set of roots that every filesystem tool path must resolve
   inside.  ``resolve()`` rejects traversal, host absolute paths into the
   launch directory (unless explicitly allowed) and — importantly — symlink
   escapes, by resolving the whole path including
   the parent of a not-yet-existing file before checking containment.

``CommandRunner``
   Runs an authorized argv directly, as a child process leading a process
   group of its own, in the session workspace, with the session's
   environment and its scratch as ``TMPDIR`` (``tool_runtime_command_env()``).
   git gets ``GIT_TERMINAL_PROMPT=0``, ``GIT_EDITOR=true``, ``GIT_PAGER=cat``
   and ``PAGER=cat`` where the environment does not set them, and, with a
   GitLab token configured, a credential helper for the GitLab host that
   reads the token only when git asks.  It owns the wall timeout and
   the per-stream output bound; a timeout or a cancelled turn kills the whole
   group, ``SIGTERM`` then ``SIGKILL``, with bounded waits only.

``AuditLogger``
   Append-only, metadata only.  ``KEY=value`` assignments that look like
   secrets are redacted, and leading environment assignments are stripped
   before the executable summary is derived.

Result
------

``ToolResult``
   The single result type: ``status``, a required one-line ``summary``,
   ``stdout``, ``stderr``, ``exit_code`` and ``changed_paths``.  ``status`` is
   one of ``ok``, ``denied``, ``cancelled``, ``invalid_path``, ``not_found``,
   ``timeout``, ``failed``.

Life of a tool call
===================

#. ``ToolExposurePolicy`` supplies the role's model-visible registry view.
#. The model proposes a tool call and ``ToolRouter`` validates its schema.
#. The router's hard gates run: the request scope and the target policy
   (sibling targets, generated and snapshot targets, what a shell command
   writes, searches outside the project), then the execution modes the tool's
   spec declares (``execution_modes``).
#. The router invokes the registered handler and observer hooks.
#. ``CommandPolicy::classify()`` classifies the command.
#. The classification is intersected with the capabilities the current mode
   grants.  Anything not granted ends here.
#. In ``ASK`` mode a confirmation is requested for mutating or network work.
#. ``ToolRuntimeCommandRunner`` runs the command directly, in its own
   process group, under the wall timeout; isolation and privileges are the
   container's (:ref:`isolation`).
#. The substrate returns a ``ToolResult``; the router normalizes it as a
   ``ToolResultEnvelope``.
#. Large safe output is kept in ``ResultStore`` while only a bounded preview is
   rendered into model context.
#. Grounded mutations update ``WorkingState`` and mutating attempts are
   recorded by ``AuditLogger``.

A refusal of the :term:`target policy` attaches to the file, not to the tool
(:ref:`control_plane`).  The decision is taken on the path as written and on
the file it reaches, so a link or a ``..`` does not change it.  Git metadata
(``.git`` and the git directory a ``.git`` file names) is refused the same
way, for the file tools and for every shell write the command policy reads.

.. _refusal_breaker:

Repeated refusals
=================

A refusal is deterministic, so asking again cannot change it.  When a turn
asks for the same refused operation five times -- the same tool, target and
refusal once spacing, quoting, a leading ``./`` and trailing slashes are set
aside -- it is stopped with an answer that names the refusal, and the stop is
emitted as a ``repeated_refusal_stopped`` trace event, kept when tracing is on
(``SPEARKA_TRACE``).  ``SPEARKA_REFUSAL_REPEATS`` sets the limit, and
``SPEARKA_RESPONSE_MAX_TOKENS`` bounds a single model response
(:doc:`/using/configuration`).

The core's ``terminal`` has bounds of its own: a call runs for 180 s unless
it asks for another ``timeout``, and one above 600 s is refused; its output is
cut to 50 000 characters, keeping the head and the tail (``agent/tools.cpp``).
The timeout replaces the command runner's own default (45 s) for that call only.
