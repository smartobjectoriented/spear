.. _harness:

==================
The execution path
==================

The reason this documentation exists. Everything else here serves a model
that answers questions; this part is what happens when the model stops
answering and starts *doing* — running a command, writing a file, opening a
socket on the machine you are reading this on.

The :term:`harness` decides *whether* an action runs: modes, capabilities,
the command classification and the operator's consent.  It does not confine
what runs: isolation and privileges are Docker's, and a run outside a
container has none (:ref:`isolation`).

Read the pages in this order.  Each one assumes the one before it.

.. toctree::
   :maxdepth: 2

   tool_harness
   security_model
   network
   browser
   final_harness_audit
   internals
   exploration

:doc:`/harness/tool_harness` is the spine: what a tool is, how one is selected, the
control plane and the decision, boundary and execution layers a call passes,
and what the harness knows about a call before it runs. :doc:`/harness/security_model`
holds the authorization rules that decide whether it runs at all.

It also says what the container bounds: privileges, memory, processes and
network (:ref:`isolation`). :doc:`/harness/network` tells apart the paths a
command, a Web tool and a browser call take to the network.

:doc:`/harness/browser` is SPEARKA Chrome: how SPEARKA drives the user's own
Chrome, and where that path's boundary runs.

:doc:`/harness/final_harness_audit` closes the section with the whole harness on one
sheet: what is on by default, what is optional and what is experimental.
:doc:`/harness/internals` is for contributors: who owns what inside the runtime.

:doc:`/harness/exploration` maps the coding loop, deterministic observations, advisory feedback, enforced stops and the experimental protocol for diagnosing excessive exploration.
