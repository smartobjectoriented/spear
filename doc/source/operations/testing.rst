.. _testing:

=======
Testing
=======

.. figure:: /img/SPEARKA-Testing.svg
   :width: 100%
   :alt: Test topology

   Always-on suites, opt-in suites, and what each one needs.

Running the suites
==================

The tests are C++ programs built with the rest of the tree; ``make test`` builds
everything and runs them all through ``ctest``:

.. code-block:: console

   $ cd ~/spearka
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
exit status is what ``ctest`` counts.  ``-DSPEARKA_BUILD_TESTS=OFF`` leaves them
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

The embedding worker's bit-for-bit equivalence with the Python one it
replaced is not checked by the C suites.  Neither is a command run inside the
container under Docker's options (:ref:`isolation`): after a change to the
launcher, check by hand with a real session in ``ASK`` or ``AUTO`` mode — a
command that runs, a command that times out — then look for residual state
(`Residual state`_).

Negative properties
-------------------

Much of the value is in asserting that things **do not** happen.  These are
easy to satisfy by accident with a test that only checks a return status, so
the tests check the effect instead: the marker file a refused command would
have created does not exist, the refused write left the file as it was, the
denied call recorded no mutation.

Determinism
===========

The suites are deterministic: they use scripted model backends and
temporary state, never the operator's.

Residual state
==============

A command leads a process group of its own, killed as a whole on timeout or
cancellation.  After a session that ran commands, nothing it started should
remain:

.. code-block:: console

   $ ps -eo pid,pgid,args | grep -v grep | grep <command>
   (nothing)

Live smoke test
===============

The end-to-end check that serving and the backend contract are both healthy is
in :ref:`backends_smoke_test`; the expected answer is ``stop`` /
``SPEARKA-BACKEND-OK`` / no tool call.
