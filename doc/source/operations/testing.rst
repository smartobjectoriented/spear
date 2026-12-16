.. _testing:

=======
Testing
=======

.. figure:: /img/SPEAR-Testing.svg
   :width: 100%
   :alt: Test topology

   Always-on suites, opt-in suites, and what each one needs.

Running the suites
==================

The tests are C++ programs built with the rest of the tree; ``make test`` builds
everything and runs them all through ``ctest``:

.. code-block:: console

   $ cd ~/spear
   $ make test
   100% tests passed, 0 tests failed out of …

``ctest`` takes its usual options from the build directory, for one program or
a family of them:

.. code-block:: console

   $ ctest --test-dir build --output-on-failure -R client_test_command_policy
   $ ctest --test-dir build -R 'client_test_standard_'

Each ``test_*.c`` is one program, named after its directory: ``common_*`` for
the common library (``src/common/tests/``), ``client_*`` for the functional
blocks (``src/client/tests/``), ``server_*`` for the embedding worker
(``src/server/tests/``) and ``tools_*`` for the documentation and image tools
(``src/tools/``).  A program runs every check it holds
and reports each failure with its file and line (``src/include/common/sp_test.h``); its
exit status is what ``ctest`` counts.  ``-DSPEAR_BUILD_TESTS=OFF`` leaves them
out of the build.

Together they cover the :term:`coding core` and its :term:`control plane`, the
evidence plane and its verdicts, the :term:`normative runtime` and the
:term:`MIXED` orchestration, workspace context, knowledge and capabilities,
sessions, verification, checkpoints, the tool architecture, the security
substrate, retrieval and the vector store — with scripted backends and
in-process HTTP servers standing in for the model and the embedding endpoint;
none needs a real model API.  The web pair (``test_web_search``,
``test_web_fetch``) and the local supervisor (``test_local_supervisor``,
``test_local_supervisor_review``, ``test_local_supervisor_store``) run against
a fake transport and test-private temporary directories, with no live bridge
and no network.

A test never touches the operator's own state.  One that names no state
directory is given a temporary one (``state_paths_test_state_root()``),
removed when the run exits, and the knowledge store refuses to open its
default path under test at all.

``.github/workflows/build.yml`` configures, builds and runs the whole set on
every push and pull request, on Ubuntu 24.04 with the packages of
:ref:`installation`.  Locally the suites are run the same way — the programs a
change touches while working on it, ``make test`` before a pull request and on
the commit a release tags (:doc:`/contributing/release_process`).

What the suites do not cover
============================

The Python implementation had opt-in suites that exercised the real
mechanisms — outbound DNS and TLS through ``slirp4netns``, real transient
cgroup scopes, the network attachment race under injected delays, and the
embedding worker's bit-for-bit equivalence with the one it replaced.  They
have not been ported: the C tests check the profiles, the argv the harness
builds and the decisions it takes, not a live sandbox.  After a change to the
sandbox, the network path or resource control, check them by hand with a
real session in ``ASK`` or ``AUTO`` mode (a command that needs the network, a
command that exceeds its memory limit, a command that times out), then look
for residual state (`Residual state`_).

Negative properties
-------------------

Much of the value is in asserting that things **do not** happen.  These are
easy to satisfy by accident with a test that only checks a return status, so
the tests check the effect instead: the marker file a refused command would
have created does not exist, the refused write left the file as it was, the
denied call recorded no mutation.

Determinism
===========

The suites are deterministic.  One property requires care in any test or
diagnostic that watches a live command:

.. admonition:: Do not instrument the critical window
   :class: warning

   Any synchronous work between reading bwrap's info-fd and spawning the
   network helper breaks the network path (:doc:`/harness/network`).  A test that wants
   to observe the live scope must sample from a **side thread**, and that
   thread must be cheap — an early version scanned all of ``/proc`` every
   10 ms and made the suite flaky by contention alone.  Sample through
   ``/proc/self/task/*/children`` rather than a full ``/proc`` walk.

A second property is worth knowing: under heavy artificial CPU load a
networked command can still hit ``slirp4netns failed to become ready``,
because the readiness wait is a wall-clock timeout.  That is a property of the
timeout, not of the attachment.

Residual state
==============

No test starts a real sandbox, so residual state is checked by hand after a
session that ran commands.  All three must come back empty:

.. code-block:: console

   $ systemctl --user list-units --all 'spear-tool-*' --no-legend | wc -l
   0
   $ pgrep -a bwrap ; pgrep -a slirp4netns
   (nothing)
   $ ls /sys/fs/cgroup/user.slice/user-*.slice/user@*.service/app.slice/spear-tool-* 2>/dev/null
   (nothing)

.. note::

   Orphan ``bwrap`` processes observed during development came from ad-hoc
   diagnostic scripts that killed ``bwrap`` without going through the pidfd
   sequence — not from the runtime.  They are recognisable by their workspace
   path: the runtime always uses a ``/tmp/spear-slirp-`` prefix.

Live smoke test
===============

The end-to-end check that serving and the backend contract are both healthy is
in :ref:`backends_smoke_test`; the expected answer is ``stop`` /
``SPEAR-BACKEND-OK`` / no tool call.
