.. _architecture:

============
Architecture
============

.. figure:: /img/SPEARKA-Architecture-Overview.svg
   :width: 100%
   :alt: SPEARKA 0.7.0 architecture showing the operator workstation, VS Code, Chrome,
         the containerized client, the GPU server and the knowledge layers

   SPEARKA 0.7.0. Each of the 33 functional blocks maps to a source
   directory. Client paths are relative to ``src/client/``. The VS Code
   panel is a ``spearka-chat`` session shown in the editor (:ref:`vscode`).
   The Coding Core includes ``agent/integration/`` and ``agent/hermes/``.
   The knowledge layers share the ``client/knowledge/`` layout.
   Project files take precedence over base files, which in turn take
   precedence over harness files with the same relative path.
   The harness runs authorized commands directly via ``harness/execution/``.
   SAFE, ASK and AUTO still govern tool authorization; Docker supplies the
   isolation and privilege limits. A session started directly on the host
   has no container isolation. The diagrams below detail the control flows.

The **SPEARKA Client** runs in the operator container. From the host terminal,
run ``spearka`` to enter the container, then ``spearka-chat`` to start a local
session. This does not require the ChatGPT bridge. Alternatively, ChatGPT
controls a session through the MCP bridge; the local supervisor drives that
same bridge. In both cases the interactive CLI is the entry point to the
Task Controller.

The CLI distinguishes the local human terminal from bridge and piped input.
Local shell commands can execute directly in the container Bash; model
terminal calls and remote shell commands still cross the Tool Execution
Host's policy and audit. The host launcher can bind a selected import
file read-only, without exposing a host shell. See :doc:`/using/usage`
and :doc:`/harness/security_model`.

The **SPEARKA Server** provides inference and remote embedding services.
What happens inside the served model, from a token down to the weights, is
shown in :ref:`model_layers`.
The agentic control logic stays in the client. The Tool Execution Host is
the ``harness/`` component, whose concrete ``SpearkaHost`` class implements
the coding core's ``Host`` interface. It is not the client/server boundary.

Source architecture
===================

.. figure:: /img/SPEARKA-Architecture-01.svg
   :width: 100%
   :alt: Technical source architecture and selected control and data flows

   Technical overview of the implemented source architecture. Paths are
   relative to ``src/client/`` unless prefixed by ``server/``. The arrows show
   selected functional flows rather than every import.

.. figure:: /img/SPEARKA-Source_architecture.svg
   :width: 100%
   :alt: Implemented SPEARKA source packages, one directory per functional block

   Implemented package boundaries. Paths are relative to ``src/client/``
   unless explicitly prefixed by ``server/``. The functional flow diagrams below
   describe how the blocks communicate.

The source tree follows the functional decomposition, including the
exploration, learning, task, completion and state packages. See
:doc:`/operations/directory_layout` for the full package inventory and the
block-to-directory mapping table. The ``exploration/`` package owns advisory
monitoring; ``learning/`` owns causal, trajectory and strategy guidance,
independently of offline training. The shared runtime adapter remains in
``agent/integration/`` and the copied Hermes code in ``agent/hermes/``, both
part of the Coding Core block; the normative logic and MIXED orchestration
reside in ``normative/`` and ``normative/mixed/``. EXPLORATION-03C is a
historical experimental candidate, not active in the migrated runtime.

.. _infrastructure_overview:

Infrastructure overview
=======================

Before the internals, the whole platform on one page.  Read it from the left:
an operator's question or change request enters through ``spearka-chat`` and
reaches the reasoning and :term:`control plane`, which draws on two sources of
evidence kept apart on purpose — the authoritative, normative one (standards,
in warm) and the implementation one (repositories, corpora, local tools and
build outputs, in blue).  The model backends only reason; everything that
touches a tree goes through the execution environment and its workspace
and read/write authorization checks. Docker, not the command classifier,
provides the physical isolation boundary.  What comes out on the right is either
grounded — an answer, a plan, a change, a validation result — or an explicit
refusal to answer when the evidence is insufficient.

.. figure:: /img/SPEARKA-Infrastructure.svg
   :width: 100%
   :alt: SPEARKA infrastructure: user and session, normative and implementation
         evidence, model backends, the runtime and control plane, the
         execution environment, and the outputs

   The SPEARKA infrastructure.  The two sources of truth — specification and
   implementation — are kept separate and reconciled only in the runtime.

.. _deployment:

Where each part runs
====================

A typical remote-inference deployment separates the operator machine and inference host. The optional ChatGPT bridge and local supervisor add control clients, not additional model runtimes.  The operator machine — a workstation, or the
container that stands for one — runs ``spearka-chat`` and everything that
touches a tree or keeps state: the control plane, the coding core and the
normative runtime, the shell commands, builds and tests; native Web tools use the controller network, the
project trees, the retrieval index and the state directory.  The inference
host holds the GPU and runs only the ``server/`` component: ``llama-server``
behind the ``spearka-inference`` unit, serving the model on ``:8010``, the
embedding worker that indexing calls over SSH, and fine-tuning.

Two things cross between them.  Every model call goes through an SSH tunnel
that ``spearka-chat --reds`` opens from ``127.0.0.1:8082`` to the host's
``:8010``; the prompt carries what the tools read, so that is what the host
sees.  Indexing sends document chunks to the embedding worker and gets vectors
back; a query is embedded on the operator machine and never leaves it.

.. figure:: /img/SPEARKA-Deployment.svg
   :width: 100%
   :alt: The operator machine runs spearka-chat, its commands, the project trees,
         retrieval and state; the inference host runs llama-server, the
         embedding worker and fine-tuning; a tunnel carries chat completions
         and an SSH call carries document chunks to embed

   Where each part runs, and what crosses between the two machines.

Setting up the host is :doc:`/model/inference_host`; the ports and the other
endpoints the client can use instead are in :ref:`backend_ports`.

What a turn is told about its workspace — rules, skills, :term:`workspace knowledge`,
project metadata — and the external capabilities it may reach are selected by
the control plane per workspace and request class; they are described below
(:ref:`context_selection`, :doc:`/using/knowledge`, :doc:`/using/capabilities`).

.. _request_classes:

Request classes and execution paths
===================================

Every request is classified before anything runs, from the request's own words
and from whether a standard is engaged for the session:

.. list-table::
   :header-rows: 1
   :widths: 20 80

   * - Class
     - What it is
   * - ``GENERAL``
     - general unbound request, including recognized standalone self-improvement
   * - ``IMPLEMENTATION``
     - about the working tree: read it, change it, build it, test it
   * - ``NORMATIVE``
     - about what a bound standard requires
   * - ``MIXED``
     - a change to the tree that must satisfy the bound standard

.. figure:: /img/SPEARKA-Requests.svg
   :width: 100%
   :alt: Request routing: the task controller sends unbound requests to the
         coding core behind SpearkaHost, normative requests to the normative
         runtime, and MIXED requests through the three-pass orchestration

   One request, one class, one path.

The class decides the path:

**The coding core, behind SpearkaHost** — every request with no standard engaged.
This is the **General Implementation Path**: request classification
(``task/classification/``) routes ``GENERAL`` and ``IMPLEMENTATION`` requests
through the Task Controller (``task/task_controller.cpp``) to the coding core
(``agent/``), whose every call crosses :term:`SpearkaHost`. The coding view
selects the dedicated ``coding`` namespace in ``ToolRegistry`` and passes that
namespace to ``ToolRouter.authorize``; same-name native and Hermes tool
contracts therefore remain isolated. The exposure layer projects the
Hermes-compatible schema while the registry retains validation-only policy
fields for the shared names. Handler execution still uses the
coding dispatch path so its ``ToolRecord`` remains the source for evidence,
training and replay. A typed ``envelope_to_record`` adapter is prepared and
tested, but is not yet active in the live path. The cutover must preserve
command authorization, refusal wording, repeat behavior and model-visible output.
It is a route in the diagrams, not a directory block.
A standalone tool-calling loop with six filesystem/terminal tools and the native Web pair when admitted; every call crosses
:term:`SpearkaHost`, the control plane. The turn ends with :term:`implementation
evidence` computed from the record of what the calls did, never from the
model's account of it (:doc:`/reasoning/evidence`); the checks that may verify
it are the project's declared and probed commands (:doc:`/using/projects`). The
:term:`coding core` needs an OpenAI-compatible endpoint; the provider-neutral normative runtime also supports the Anthropic backend. See :doc:`/reasoning/implementation`.

**The normative runtime** — requests in a session where a standard is engaged.
The provider-neutral ``AgentRuntime`` loop with the standard's tools, provision
records and the answer guards. It answers normative questions, and holds a
change asked for in such a session that is not :term:`MIXED` to a five-stage workflow.
See :doc:`/reasoning/standards` and :doc:`/reasoning/workflow`.

**The MIXED orchestration** — a change that must satisfy the bound standard.
The :term:`normative runtime` runs first, read-only; its cited provisions become a
:term:`constraint packet`; the coding core makes the change; a post-check judges the
final source against the packet by deterministic evidence providers. The
verdict composes the implementation evidence with a normative status:
compliance only from :term:`normative evidence`, otherwise ``NOT_DEMONSTRATED``. See
:doc:`/reasoning/mixed`.

The paths share the :term:`harness` underneath — workspace, command policy,
command runner, audit — and none of them lets a model's statement stand as evidence.

Each path is also given only its own context. A turn starts from its workspace
— the registered project, or an unregistered tree on its own — and a
deterministic selector (``context_selection.cpp``) keeps the context its class
and pass call for, of this workspace or explicitly generic: rules, skills,
workspace knowledge, project metadata and external capabilities. Every
eligible skill is offered — there is no similarity gate, only a bound of eight
per turn — and knowledge and capabilities reach the passes that run on the
coding core, never a normative one. The selector also names the tool family;
every decision is traced and none is shown to the model
(:ref:`context_selection`).

Runtime components
==================

.. figure:: /img/SPEARKA-Final_architecture.svg
   :width: 100%
   :alt: Runtime components, integration boundaries and evidence flow

   Component ownership and feedback paths. The coding model selects actions;
   deterministic monitors observe them and return advisory guidance.

The coding core (``src/client/agent/``) is separated from SPEARKA policy: it calls a
``Host`` interface for every read, write and command, and ``SpearkaHost``
implements that interface with SPEARKA's policy. Its evidence is turned into the
implementation verdict by ``completion/verdict.cpp``. In front of every mutation,
``target_policy.cpp`` applies the :term:`target policy`
(:doc:`/harness/security_model`), and ``refusal_breaker.cpp`` stops a turn that
keeps repeating a refused operation (:doc:`/harness/tool_harness`). The capability
gateway (``capability_gateway.cpp``) answers the ``spearka-capability`` host
command itself, never through a shell. The MIXED orchestration
(``mixed_orchestration.cpp``) composes the two runtimes and the normative
evidence modules (``normative_constraints``, ``normative_coverage``,
``normative_predicates``, ``normative_evidence``); it changes neither.

The ``AgentRuntime`` can also run Explorer and Reviewer roles with isolated
contexts and read-only tools; they are experimental and off by default.

Where state is kept
===================

Sessions, tool results, checkpoints, traces and workspace knowledge live in the
state directory, each with its own owner (:doc:`/operations/directory_layout`;
retention in :doc:`/harness/internals`).  Turns are also recorded as
trajectories, which the training subsystem curates into datasets outside the
turn (:doc:`/model/training`).

Contributor internals — task ownership, context composition, dependency
direction and the model capability boundary — are described in
:doc:`/harness/internals`.

.. _provenance:

Provenance
==========

The coding core is SPEARKA's own module, built by porting the coding loop and the
coding tools of Hermes Agent (Nous Research, MIT license) function by function,
and verifying the port against results captured from Hermes itself. What sits
around it — SpearkaHost, the command policy and runner, the evidence plane, the
normative runtime and the MIXED orchestration — is SPEARKA's. Every file copied
or adapted, with its upstream revision, its license and its destination, is
listed in ``THIRD_PARTY_NOTICES.md`` at the repository root.

Control clients and feedback
============================

The local CLI, ChatGPT session bridge and local supervisor are distinct
entry points or control clients. The bridge drives real sessions and exposes
their recorded results; the supervisor dispatches finite plans and checks
explicit acceptance predicates. Neither is the model's inner tool-selection
loop. Source-backed sessions use an immutable snapshot of the checkout
through spearka-chat-source; a normal image session uses the packaged code.
See :doc:`/using/supervision`.

Inside a coding turn, the integration in agent_core_turn.cpp adds the current
objective, selected context and advisory feedback from exploration, progress,
causal review and optional learned observations. These mechanisms observe
activity, not semantic progress by themselves. See :doc:`/harness/exploration`.

The integrated objective checkpoint (EXPLORATION-03C) is an experimental
candidate, not part of the reference runtime. It asks the same coding model
to state a structured decision in its next ordinary response at an existing
stall or periodic-review boundary. It neither adds a reviewer model call
nor changes the tool authorization boundary. See :ref:`integrated_checkpoint`.
