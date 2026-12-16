.. _uml_classes_harness:

================================
Classes: confined execution path
================================

The classes of ``src/client/harness`` and its four sub-blocks: the Tool
Execution Host (``harness/``), Workspace & Sandbox (``harness/sandbox/``),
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
``provenance.h``, ``sandbox/session_scratch.h``, ``web/web_search.h``,
``safeguards/control_overrides.h`` and ``safeguards/target_policy.h``; the
functions of ``attach_control.h``, ``safeguards/write_protection.h``,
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

*SpearHost and the control-plane doors (harness/control_plane.h, runtime_status.h)*

``SpearHost`` (``control_plane.h``) is the coding core's ``Host``: it
overrides the protected ``*_hook`` operations of ``agent/host.h`` so that
every read, write, delete, command, web and browser call of the core crosses
SPEAR's authorization and workspace resolution (:ref:`control_plane`).  Its
behaviour is injected through ``spear_host_opts``, a set of function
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

These are the decision vocabulary shared by the sandbox and the safeguards.
``CapabilityPolicy`` holds one capability set per ``execution_mode``
(``SAFE``, ``ASK``, ``AUTO``); ``for_mode()`` is the only way to ask what a
mode grants, and ``without_network()`` derives the policy of a session whose
network is closed.  ``command_classification`` is the verdict of the
command policy, and ``network_backend`` selects closed or ``slirp4netns``
networking in the sandbox (:ref:`network`).  ``ToolResult`` is the status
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

.. _uml_classes_harness_sandbox:

Workspace & Sandbox: confinement
--------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-sandbox.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-sandbox.svg

.. rst-class:: center

*Workspace and the bubblewrap sandbox (harness/sandbox/workspace.h, sandbox.h)*

``Workspace`` is the boundary layer: a set of canonical roots that every
tool path must ``resolve()`` inside, symlinks included.  ``BubblewrapSandbox``
is the execution layer: ``build_argv()`` turns a workspace, an
``ExecutionProfile`` and a ``network_backend`` into a ``bwrap`` command line
laid out by its ``SandboxSpec``, and ``run()`` executes it, optionally under
a ``SystemdScopeRunner``.  ``sandbox_availability`` makes the sandbox fail
closed: a run never falls back to the host when ``bwrap`` is absent or
refused.  ``bubblewrap_sandbox_opts`` is shown without members; see
:ref:`sandbox` and :ref:`network`.

Workspace & Sandbox: resource control and audit
-----------------------------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/classes_harness-resources.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/classes_harness-resources.svg

.. rst-class:: center

*Command runner, execution profile and resource limits (harness/sandbox/tool_runtime.h, resource_control.h)*

``ToolRuntimeCommandRunner`` owns the resource contracts and the sandbox
instance: the layers above it know nothing of ``prlimit`` or cgroups.
``ExecutionProfile`` is the pure contract derived from the granted
capabilities.  ``ResourceLimits`` become ``prlimit`` options;
``CgroupLimits`` become ``systemd-run`` properties that ``SystemdScopeRunner``
applies in a transient scope, after ``availability_for()`` has checked the
``cgroup_availability`` of the host (:ref:`resource_control`).
``AuditLogger`` records each mutation with the mode, the required and the
granted capabilities.  ``tool_runtime_command_runner_opts`` and
``systemd_scope_runner_opts`` are shown without members; the free functions
of ``session_scratch.h`` manage the per-session scratch directory.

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
mutation.  ``cleanup_plan()`` and ``git_writes()`` decompose a command into
``command_policy_cleanup_step`` and ``command_policy_git_step`` so a removal
or a git write can be checked path by path.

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
completion.  ``ProtectedTrees`` lists the git, output and control trees of a
root that ``write_protection.h`` binds back read-only inside the sandbox, so
the kernel refuses the write whatever program attempts it;
``PersistenceCheckVerification`` says whether a patch series, applied to the
pinned pristine copy, reproduces the attached tree; ``Approval`` binds
an operator approval to a ``ProvisionRecord`` of the normative package.
``safeguards/target_policy.h`` and ``control_overrides.h`` hold the
remaining refusals as free functions.
