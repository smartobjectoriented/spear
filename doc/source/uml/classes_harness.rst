.. _uml_classes_harness:

=========================
Classes: execution path
=========================

The classes of ``src/client/harness`` and its four sub-blocks: the Tool
Execution Host (``harness/``), Workspace & Execution (``harness/execution/``),
Native Web Tools (``harness/web/``), External MCP (``harness/mcp/``) and the
Enforced Safeguards (``harness/safeguards/``).  Headers are under
``src/include/client/harness``.  The prose behind these types is in
:ref:`harness`, :ref:`tool_harness` and :ref:`security_model`.

In every diagram the frame of the sub-block being described holds its
classes with their members; a class of another harness sub-block appears in
its own frame with its name only, and classes of other packages sit in frames
marked ``<<external>>``.  Members are a selection: the fields and operations
that carry the design, with parameter lists abbreviated.  Option structs
(``*_opts``) are drawn as ``struct``.

Several headers declare free functions and no class: ``host_commands.h``,
``provenance.h``, ``execution/session_scratch.h``, ``web/web_search.h``,
``safeguards/control_overrides.h`` and ``safeguards/target_policy.h``; the
functions of ``attach_control.h``,
``safeguards/mutation_boundary.h`` and ``safeguards/persistence_check.h`` are
likewise not drawn.  They appear in the prose where they matter.

.. _uml_classes_harness_host:

Tool Execution Host: the control plane
--------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-control-plane.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-control-plane.svg

.. rst-class:: center

*SpearkaHost and the control-plane doors (harness/control_plane.h, runtime_status.h)*

``SpearkaHost`` (``control_plane.h``) is the coding core's ``Host``: it
overrides the protected ``*_hook`` operations of ``agent/host.h`` so that
every read, write, delete, command, web and browser call of the core crosses
SPEARKA's authorization and workspace resolution (:ref:`control_plane`).  Its
behaviour is injected through ``spearka_host_opts``, a set of function
pointers, which keeps the harness free of a dependency on the task layer.
Commands the host answers itself go through ``ControlPlaneDoor``, an abstract
``run()``; the three doors are the capability ``Gateway`` (detailed under
:ref:`uml_classes_harness_mcp`), ``RuntimeStatusDoor`` and the state
package's ``WorkspaceKnowledgeDoor``.  The free functions of
``host_commands.h`` recognise the command names these doors serve, and
``provenance.h`` records which paths existed at session start so a removal
can be refused.

Tool Execution Host: registry, exposure and selection
-----------------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-tool-registry.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-tool-registry.svg

.. rst-class:: center

*Tool registry, exposure policy and tool selection (harness/tool_registry.h, tool_exposure.h, tool_selection.h)*

``ToolRegistry`` owns one ``ToolSpec`` per tool and toolset; a spec states
its ``tool_category``, its ``tool_mutability`` and the capabilities and
execution modes it requires, which is what the router and the exposure
policy decide on.  ``ToolExposurePolicy::select()`` turns the registry into
the ``ToolView`` of one agent role, from the role's allowed tools and what is
known of the turn (``tool_exposure_policy_select_opts``); a read-only or
advisory objective marks the view, and ``floor()`` gives the tools a role
always keeps.  ``ToolSelector`` then picks
the tool family of a phase; ``DeterministicToolSelector`` is the only
implementation, and ``ToolSelection::check_contract()`` verifies the result
against the registry.  ``tool_spec_opts`` and
``tool_registry_list_specs_opts`` are shown without members.

Tool Execution Host: routing a call
-----------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-tool-router.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-tool-router.svg

.. rst-class:: center

*ToolRouter, its execution context and result types (harness/tool_router.h, observation_ledger.h)*

``ToolRouter::execute()`` runs one call against a ``ToolExecutionContext``,
which carries everything a handler may touch: the trace, the result store,
the cancellation token, the request scope, the checkpoint, and the
``write_gate`` and ``command_executor`` callbacks.  A handler returns a
``ToolHandlerResult``; the router normalises it into a
``ToolResultEnvelope``, the one shape the core sees.  The
``tool_result_status`` values separate a call that ran and failed from one
that was ``DENIED`` or never executed (``not_executed()``), and
``invalidates_reads()`` decides when cached reads go stale.  ``Ledger``
(``observation_ledger.h``) counts equivalent reads and searches per key,
whichever tool made them; it is advisory only: ``redirect()`` gives a
reminder after a run of stale calls, and no read is ever refused.

Tool Execution Host: checkpoints
--------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-checkpoint.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-checkpoint.svg

.. rst-class:: center

*Checkpoint and rollback (harness/checkpoint.h)*

``CheckpointManager`` captures the original bytes of a path before its first
mutation and records each mutation in a ``CheckpointPath`` keyed by relative
path.  ``rollback()`` restores them and reports a ``RollbackResult`` with one
``PathRollbackResult`` per path.  Notice the ``CONFLICT`` values at every
level: a file that no longer matches what the task left was changed by
someone else and is reported, never overwritten; with ``all_or_nothing``
one such path refuses the whole rollback before anything is written.

Tool Execution Host: shared primitives
--------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-primitives.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-primitives.svg

.. rst-class:: center

*Execution modes, capabilities and ToolResult (harness/tool_primitives.h)*

These are the decision vocabulary shared by the command runner and the
safeguards.
``CapabilityPolicy`` holds one capability set per ``execution_mode``
(``SAFE``, ``ASK``, ``AUTO``); ``for_mode()`` is the only way to ask what a
mode grants, and ``without_network()`` derives the policy of a session whose
network is closed.  ``command_classification`` is the verdict of the
command policy.  ``ToolResult`` is the status
object the lower layers return in place of an exception.

Tool Execution Host: GitLab merge and attach control
----------------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-gitlab-attach.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-gitlab-attach.svg

.. rst-class:: center

*GitLab merge-request and GitHub pull-request clients, attach-control results (harness/gitlab_mr.h, github_mr.h, attach_control.h)*

``GitlabMrClient`` reads a merge request's status and checks and merges it
only when the session's ``mode`` allows: denied in ``MODE_SAFE``, confirmed
by the operator in ``MODE_ASK``, gated by the merge capability in
``MODE_AUTO``.  The HTTP layer is the ``GitlabMrTransport`` seam, with
``UrllibTransport`` as the production implementation, so tests can script
replies.  The two ``attach_control`` structs belong to the free functions
that keep the ``<tree>.attach.*`` metadata of a layered build out of the
model's reach; a refresh carries the
``PersistenceCheckVerification`` of the safeguards.

The general GitLab tools reuse that client and its transport
(harness/gitlab_api.h): ``gitlab_api_request()`` sends any REST call under the
configured base, expanding ``:id`` and ``:group`` and following pages,
``gitlab_api_graphql()`` posts to the GraphQL endpoint beside it, and both
return a ``GitlabApiReply`` that renders the bounded, token-redacted text the
model reads and the summary the audit trail keeps.

``GithubMrClient`` is the same shape for GitHub pull requests
(harness/github_mr.h), with its own ``GithubMrTransport`` seam and
``github_mode``: the tools ``github_mr_status`` and ``github_mr_merge`` act on
one operator-configured repository, denied in ``GITHUB_MODE_SAFE``, confirmed
by the operator in ``GITHUB_MODE_ASK``, gated by the dedicated ``github:merge``
capability in ``GITHUB_MODE_AUTO``, and dropped with the network grant when
the session has no network.  CI evidence is bounded and counted: a list whose
total exceeds 100 entries, or whose counted total disagrees with the entries
returned, is refused rather than merged on partial evidence.  A merge
re-checks every precondition after the CI read, sends the expected SHA as
the API's own precondition, verifies the merged pull request afterwards and
never retries.  There is no CI-exception path: CI is never bypassed.

.. _uml_classes_harness_execution:

Workspace & Execution
---------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-execution.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-execution.svg

.. rst-class:: center

*Workspace, command runner and audit log (harness/execution/workspace.h, tool_runtime.h)*

``Workspace`` is the boundary layer: a set of canonical roots that every
tool path must ``resolve()`` inside, symlinks included.
``ToolRuntimeCommandRunner`` runs an authorized argv directly, in the
workspace, as the leader of a process group of its own; ``run()`` kills the
whole group on timeout or cancellation.  It confines nothing: isolation and
privileges are the container's (:ref:`isolation`).  ``AuditLogger`` records
each mutation with the mode, the required and the granted capabilities.  The
free functions of ``session_scratch.h`` manage the per-session scratch
directory, the commands' ``TMPDIR``.

.. _uml_classes_harness_web:

Native Web Tools
----------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-web.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-web.svg

.. rst-class:: center

*Web fetch results and responses (harness/web/web_fetch.h)*

``web_fetch_fetch()`` returns a ``FetchResult`` whose ``render()`` is the
text the model sees, cut into pages (``next_pages``) when it is long.  The
network is reached only through the ``get`` and ``resolve`` callbacks of the
option structs, which return a ``WebFetchResponse``; tests answer with a
``BufferedWebFetchResponse``.  ``web/web_search.h`` declares only functions
(``web_search_search_web()``, ``web_search_format_results()``).  See
:ref:`the-web-pair`.

.. _uml_classes_harness_mcp:

External MCP
------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-mcp.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-mcp.svg

.. rst-class:: center

*External capabilities, the gateway and the MCP provider (harness/capabilities.h, capability_gateway.h, harness/mcp/mcp_provider.h)*

The capability model lives in ``harness/`` (``capabilities.h``,
``capability_gateway.h``) and MCP is one provider of it: ``McpProvider``
implements the abstract ``CapabilityProvider``.  ``Registry`` starts a
provider from its ``ProviderConfig`` on first use, and the ``Gateway`` is the
control-plane door through which every call passes: it resolves a
``CapabilitiesCapability``, applies scope, the ``read_only`` flag and the
provider's ``write`` policy (refuse, confirm or allow), and labels what comes
back.  Everything a provider declares is data: ``CapabilitiesCapability`` can
describe an operation but never grant one (:ref:`capabilities`).

.. _uml_classes_harness_safeguards:

Enforced Safeguards: command policy
-----------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-command-policy.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-command-policy.svg

.. rst-class:: center

*Command classification and authorization (harness/safeguards/command_policy.h)*

``CommandPolicy::classify()`` parses a command into a ``CommandAssessment``
with a ``command_classification`` and the capabilities it requires; the
program lists (``read_only_bins()``, ``dangerous_bins()`` and the others)
are allowlists.  ``authorize()`` compares the requirement with the
``CapabilityPolicy`` of the mode and returns an ``AuthorizationResult``: the
granted capabilities, or a terminal ``ToolResult`` when denied or
cancelled.  ``ToolPolicy`` makes the same decision for a non-command
mutation.  ``cleanup_plan()`` decomposes a command into
``command_policy_cleanup_step`` so a removal can be checked path by path;
``git_command()`` reads a git command's global options and subcommand, which
decide what it is asked, never whether it runs.

Enforced Safeguards: breakers and verifications
-----------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-guards.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-guards.svg

.. rst-class:: center

*Breakers, mutation outcome, protected trees and approvals (harness/safeguards/)*

``RefusalBreaker`` and ``RepeatBreaker`` observe every tool call and stop
the turn when the same refused operation, or the same call with the same
result, repeats past its limit; ``tripped`` records the culprit and
``conclusion()`` the message (:ref:`refusal_breaker`).
``MutationOutcome`` is what a write or a delete actually did, observed on
disk: only a ``CHANGED`` or ``NOOP`` effect whose recovery was recorded is
``verified()``, so a ``PARTIAL`` or ``UNVERIFIED`` write is never a
completion.  ``PersistenceCheckVerification`` says whether a patch series, applied to the
pinned pristine copy, reproduces the attached tree; ``Approval`` binds
an operator approval to a ``ProvisionRecord`` of the normative package.
``safeguards/target_policy.h`` and ``control_overrides.h`` hold the
remaining refusals as free functions.
