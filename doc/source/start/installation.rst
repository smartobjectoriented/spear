.. _installation:

Installation
############

There are two ways to run SPEAR. Which one you want depends on whether you
intend to *use* it or to *change* it.

Prerequisites
*************

.. list-table::
   :header-rows: 1
   :widths: 26 74

   * - Requirement
     - Note
   * - Linux with systemd
     - the execution harness places each tool call in a transient user scope;
       without a user manager it cannot apply resource control
   * - A C++11 compiler, CMake 3.20 and ``pkg-config``
     - the harness is a set of C++ programs built from the checkout
   * - The build libraries
     - libcurl, PCRE2, SQLite 3, libxml2, OpenSSL and the Boehm
       collector (``bdw-gc``), with their development headers
   * - ``jq``, ``pdftotext`` (poppler), ``git``, ``curl``
     - read at run time: ``jq`` by the launch scripts, ``pdftotext`` to read
       PDF documents
   * - ``llama-server``
     - the embedding endpoint retrieval and indexing use; the installer
       builds one when none is found
   * - An inference endpoint
     - local, remote or hosted — see :ref:`Model backends <backends>`
   * - ``bubblewrap``
     - the sandbox layer for untrusted commands
   * - Docker *(container path only)*
     - run with the security options the harness requires
       (:ref:`container`)

A GPU is a property of the *backend*, not of the client. The client itself is
undemanding; a machine that cannot serve a model can still run SPEAR against
one that can.

Native installation
*******************

This is the path to take if you will modify the platform, re-index a corpus or
register a project.

.. code-block:: console

   $ git clone https://github.com/smartobjectoriented/spear ~/spear
   $ cd ~/spear
   $ client/deploy/install.sh

The installer checks the system packages (and installs the missing ones with
``apt-get`` when run as root), builds the programs into ``bin/``, finds or
builds a ``llama-server`` for the embeddings, and fetches the GGUF of the
active embedder (``BAAI/bge-m3`` by default) into ``~/.cache/spear/models``
(``SPEAR_EMBED_MODELS_DIR``).  It is
idempotent. Check what the :term:`harness` needs before
first use:

.. code-block:: console

   $ client/deploy/preflight.sh

On Ubuntu 24.04 and later, unprivileged user namespaces are restricted by
AppArmor and ``bwrap`` cannot start; ``sudo client/deploy/enable-sandbox.sh``
installs the profile that allows it.

The launcher is ``client/spear-chat.sh``; putting it on your ``PATH`` as
``spear-chat`` is the usual arrangement.

Building by hand
****************

The installer only wraps the build.  From the root of the checkout, ``make``
is a thin front end to CMake:

.. code-block:: console

   $ make                         # configure and build into build/
   $ make test                    # build, then run every test program (ctest)
   $ sudo make install            # the programs into $(PREFIX)/bin, /usr/local by default
   $ make CMAKE_ARGS="-DCMAKE_BUILD_TYPE=Debug -DSPEAR_WERROR=ON"

On Debian or Ubuntu the packages are:

.. code-block:: console

   $ sudo apt-get install build-essential cmake pkg-config \
         libcurl4-openssl-dev libpcre2-dev libsqlite3-dev libxml2-dev \
         libssl-dev libgc-dev \
         bubblewrap poppler-utils jq git curl

The programs land in ``bin/``; ``BUILD`` names another build directory and
``JOBS`` the parallelism.

The client is one program, ``spear-chat``.  Without a command word it is the
chat (started by the launcher ``client/spear-chat.sh``); a first word names a
group of commands: ``spear-chat corpus index-dir``, ``spear-chat bridge
serve``.  ``spear-chat --help`` lists the groups after the chat's options,
``spear-chat <group> --help`` lists a group's commands and
``spear-chat <group> <command> --help`` describes one.

.. list-table::
   :header-rows: 1
   :widths: 24 76

   * - Group
     - Commands
   * - ``corpus``
     - ``check``, ``list``, ``add``, ``rm``, ``scan``, ``reindex``, ``where``,
       ``index``, ``index-dir``, ``status``, ``mount``, ``mcp``,
       ``embed-worker``.
   * - ``bridge``
     - ``serve`` (the MCP bridge), ``stats``, ``watch``.
   * - ``supervisor``
     - ``local`` (the local supervisor), ``worker``, ``archive``.
   * - ``eval``
     - ``run``, ``runner``, ``capabilities``, ``knowledge``, ``skill-gate``,
       ``embedders`` and the ``abstention-*`` steps.
   * - ``training``
     - ``readiness``, ``freeze``, ``inspect-bundle``, ``validate-bundle``,
       ``export``, ``preference-export``.
   * - ``standard``
     - ``check``, ``review``, ``structure-review``.
   * - ``claude``
     - ``context``, ``export``.
   * - ``setup``
     - ``machine-config``, ``backend-select``, ``bake-state``,
       ``consolidate``, ``sandbox-probe``.
   * - ``acceptance-child``
     - A single command: runs a task's acceptance tests, in the sandbox
       ``spear-chat`` is copied into for them.

The other programs of ``bin/``:

.. list-table::
   :header-rows: 1
   :widths: 24 76

   * - Program
     - Use
   * - ``spear-network-watch``
     - Checks a tunnel's connectivity and recovers it; copied alone into an
       image's bootstrap kit and onto the docker host.
   * - ``spear-embed-server``
     - The embedding server.
   * - ``spear-tools``
     - The image staging (``stage-*``, ``gen-registry``) and documentation
       (``check-docs``, ``generate-diagrams``, ``render-illustration``,
       ``gen-identity``, ``logo-proof``) tools.

The CMake options:

.. list-table::
   :header-rows: 1
   :widths: 26 12 62

   * - Option
     - Default
     - Effect
   * - ``SPEAR_GC``
     - ``ON``
     - memory is managed by the Boehm garbage collector; ``OFF`` never frees,
       for runs under a sanitizer
   * - ``SPEAR_BUILD_TESTS``
     - ``ON``
     - build the test programs ``make test`` runs
   * - ``SPEAR_WERROR``
     - ``OFF``
     - treat compiler warnings as errors

The launchers find the programs in ``bin/`` of their own checkout, or in
``SPEAR_BIN_DIR``, or on ``PATH`` after ``make install``.  The programs read
their data files (prompts, tool schemas, rules) from the tree they were built
from; ``SPEAR_ROOT`` points them at another.  Moving the tree therefore means
building again, or setting ``SPEAR_ROOT``.

Container installation
**********************

If you have an inference endpoint and only want to use SPEAR, Docker is enough:

.. code-block:: console

   $ git clone https://github.com/smartobjectoriented/spear ~/spear
   $ cd ~/spear
   $ scripts/docker/build.sh        # spear:<version>-public

The build takes a while, mostly for ``llama-server`` and the embedding model.
:ref:`container_run` shows how to run the image, including the security
options without which the harness refuses to run any command.  Without
``--profile`` the build produces the ``public`` image; ``--profile private``
builds the one ``scripts/docker/spear-docker.sh`` runs on a workstation that
also has the native installation, and ``--profile reds`` the one handed to
the institute, cut to the corpora it bakes (:ref:`image-profiles`).

The inference runtime
*********************

The client does not build or download a model. Where you also serve the model
on this machine, the runtime is reconstructed from a pinned manifest rather
than from whatever is current:

.. code-block:: console

   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --dry-run
   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime
   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --verify

Every version installed comes from ``server/runtime/manifest.json``: an
immutable upstream commit, exact model shards with their publisher's hashes,
and a tested constraints file. There is no "latest" and no branch name — a
moving reference would mean the binary serving today differs from the one that
was measured, with nothing recording the change.

What ends up where
******************

.. list-table::
   :header-rows: 1
   :widths: 34 66

   * - Path
     - Holds
   * - ``client/``
     - the client's tracked content: the launcher ``spear-chat.sh``, rules,
       skills, tool schemas, evaluation data and the configuration
       templates (``local.conf.template``, ``*.example``); nothing is
       written there
   * - ``src/``
     - the code: chat, agent runtime, retrieval, execution harness, server
   * - ``server/``
     - the inference server component
   * - ``doc/``
     - this documentation
   * - ``docker/``
     - the container image: ``Dockerfile`` and entrypoint
   * - ``scripts/``
     - the operator scripts: ``spear-configure``, ``spear-image``, the
       container build and launcher under ``scripts/docker/``, the version
       helper
   * - ``~/.config/spear/``
     - the configuration directory (``SPEAR_CONFIG_DIR``, else
       ``$XDG_CONFIG_HOME/spear``): ``local.conf``, written by
       ``spear-configure``; ``projects.json``, the corpus registry for
       **this** machine; ``capabilities.json``, its external capabilities
       (MCP providers, optional; ``SPEAR_CAPABILITIES_FILE`` moves it); the
       ``active-*.conf`` choices
   * - ``~/.local/state/spear/``
     - the state directory (``SPEAR_STATE_DIR``, else
       ``$XDG_STATE_HOME/spear``): everything a session accumulates,
       the retrieval index included; its contents are in
       :doc:`/operations/directory_layout`

The untracked files are the boundary between the platform and the machine.
Nothing machine-specific belongs in a tracked file — see
:ref:`Configuration reference <configuration>`.

``local.conf`` is generated rather than written by hand. From the
repository root:

.. code-block:: console

   $ . ./env.sh                 # puts scripts/ on PATH
   $ spear-configure            # writes ~/.config/spear/local.conf
   $ spear-configure --check    # does it still match this machine?

``spear-chat setup machine-config`` runs the same script.
``client/local.conf.template`` shows every setting, commented, and ends with
a complete example configuration; copied as ``local.conf``, it is the way to
fill the file by hand.

It finds the state directory, a ``spear-private/`` tree beside the checkout
(whose knowledge a base image carries with ``--private``),
and the embedding host with the model revision both ends' caches agree on —
refusing to pin one they disagree on. A differing file is shown as a diff and
replaced only on confirmation, kept as ``local.conf.bak``; settings added
below its local-additions marker survive regeneration.  A ``local.conf``
without the generated header, such as the one ``spear --install`` writes, is
kept whole below the marker.

The first launch from a checkout moves the machine files an older checkout
kept in ``client/`` to these two directories, once
(:ref:`persistent-state`).

Checking the installation
*************************

.. code-block:: console

   $ client/spear-chat.sh --help          # the CLI, its flags and its settings

The test suite runs offline; :ref:`testing` gives the commands.

.. seealso::

   :ref:`Getting started <getting_started>` · :ref:`Model backends <backends>`
   · :ref:`Configuration reference <configuration>`
