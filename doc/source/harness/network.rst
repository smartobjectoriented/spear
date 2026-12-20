.. _network:

=======
Network
=======

SPEARKA has no network backend of its own.  A command reaches exactly the
network of the process that runs it: in a container, the network Docker gave
the container (``--network``, ``host`` by default, so that the localhost
tunnel to the inference host works); on a host run, the host's network.  To
cut a session off at the network level, run the container with
``SPEARKA_DOCKER_NETWORK=none`` (:doc:`/harness/security_model`).

The ``network`` capability remains a matter of consent, not of plumbing.  The
command classification says which commands need it (``git fetch``, ``curl``, a
package manager…); the session's mode decides whether they may run —
confirmed per command in ``ASK``, granted in ``AUTO``, never in ``SAFE`` — and
``--no-network`` takes it out of every mode (:doc:`/harness/security_model`).
Since the network is not cut beneath the command, ``--no-network`` refuses
what the classification recognizes as network use; it does not stop a
program that opens a socket on its own.

.. figure:: /img/SPEARKA-Network.svg
   :width: 100%
   :alt: Network paths of commands, Web tools and the browser

   Commands, the native Web tools and a browser call take three distinct
   paths.

Native Web tools
================

The search and fetch pair is a controller-side service, not a command.  It
runs in the chat process under its own boundary
(``harness/web/web_fetch.cpp``): its availability follows network enablement
and tool exposure, and fetch validates public destinations separately.  See
:doc:`/using/web_research`.  An :term:`external capability` provider is a host
process reached through the capability gateway.

The browser controller
======================

SPEARKA Chrome's relay listens on ``127.0.0.1`` of the container, which shares
the host's network (:ref:`browser`).  It accepts one WebSocket connection,
from SPEARKA Chrome's origin, on its secret path.  Commands run as the same user
in the same container as the controller and are not separated from it; the
model reaches the browser through ``browser_list`` and ``browser_call`` only.
