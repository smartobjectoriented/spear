.. _installation:

Installation
############

There are two ways to run SPEARKA. Which one you want depends on whether you
intend to *use* it or to *change* it.

Prerequisites
*************

.. list-table::
   :header-rows: 1
   :widths: 26 74

   * - Requirement
     - Note
   * - Linux
     - the client runs where its commands run: on the host, with the user's
       own rights and no isolation, or in the container (:ref:`isolation`)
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
   * - Docker *(container path only)*
     - isolates the commands and bounds their privileges (:ref:`container`)

A GPU is a property of the *backend*, not of the client. The client itself is
undemanding; a machine that cannot serve a model can still run SPEARKA against
one that can.

Native installation
*******************

This is the path to take if you will modify the platform, re-index a corpus or
register a project.

.. code-block:: console

   $ git clone https://github.com/spearka/spearka ~/spearka
   $ cd ~/spearka
   $ client/deploy/install.sh

The installer checks the system packages (and installs the missing ones with
``apt-get`` when run as root), builds the programs into ``bin/``, finds or
builds a ``llama-server`` for the embeddings, and fetches the GGUF of the
active embedder (``BAAI/bge-m3`` by default) into ``~/.cache/spearka/models``
(``SPEARKA_EMBED_MODELS_DIR``).  It is
idempotent. Check what the :term:`harness` needs before
first use:

.. code-block:: console

   $ client/deploy/preflight.sh

A native session runs the assistant's commands directly, with your rights and
no isolation: the container is the way to confine them.

The launcher is ``client/spearka-chat.sh``; putting it on your ``PATH`` as
``spearka-chat`` is the usual arrangement.

Building by hand
****************

The installer only wraps the build.  From the root of the checkout, ``make``
is a thin front end to CMake:

.. code-block:: console

   $ make                         # configure and build into build/
   $ make test                    # build, then run every test program (ctest)
   $ sudo make install            # the programs into $(PREFIX)/bin, /usr/local by default
   $ make CMAKE_ARGS="-DCMAKE_BUILD_TYPE=Debug -DSPEARKA_WERROR=ON"

On Debian or Ubuntu the packages are:

.. code-block:: console

   $ sudo apt-get install build-essential cmake pkg-config \
         libcurl4-openssl-dev libpcre2-dev libsqlite3-dev libxml2-dev \
         libssl-dev libgc-dev \
         poppler-utils jq git curl

The programs land in ``bin/``; ``BUILD`` names another build directory and
``JOBS`` the parallelism.

The client is one program, ``spearka-chat``.  Without a command word it is the
chat (started by the launcher ``client/spearka-chat.sh``); a first word names a
group of commands: ``spearka-chat corpus index-dir``, ``spearka-chat bridge
serve``.  ``spearka-chat --help`` lists the groups after the chat's options,
``spearka-chat <group> --help`` lists a group's commands and
``spearka-chat <group> <command> --help`` describes one.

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
       ``consolidate``.
   * - ``acceptance-child``
     - A single command: runs a task's acceptance tests, started by the
       benchmark's command runner.

The other programs of ``bin/``:

.. list-table::
   :header-rows: 1
   :widths: 24 76

   * - Program
     - Use
   * - ``spearka-network-watch``
     - Checks a tunnel's connectivity and recovers it; copied alone into an
       image's bootstrap kit and onto the docker host.
   * - ``spearka-embed-server``
     - The embedding server.
   * - ``spearka-tools``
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
   * - ``SPEARKA_GC``
     - ``ON``
     - memory is managed by the Boehm garbage collector; ``OFF`` never frees,
       for runs under a sanitizer
   * - ``SPEARKA_BUILD_TESTS``
     - ``ON``
     - build the test programs ``make test`` runs
   * - ``SPEARKA_WERROR``
     - ``OFF``
     - treat compiler warnings as errors

The launchers find the programs in ``bin/`` of their own checkout, or in
``SPEARKA_BIN_DIR``, or on ``PATH`` after ``make install``.  The programs read
their data files (prompts, tool schemas, rules) from the tree they were built
from; ``SPEARKA_ROOT`` points them at another.  Moving the tree therefore means
building again, or setting ``SPEARKA_ROOT``.

Container installation
**********************

If you have an inference endpoint and only want to use SPEARKA, Docker is enough:

.. code-block:: console

   $ git clone https://github.com/spearka/spearka ~/spearka
   $ cd ~/spearka
   $ scripts/docker/build.sh        # spearka:<version>-public

The build takes a while, mostly for ``llama-server`` and the embedding model.
:ref:`container_run` shows how to run the image, including the security
options without which the harness refuses to run any command.  Without
``--profile`` the build produces the ``public`` image; ``--profile private``
builds the one ``scripts/docker/spearka-docker.sh`` runs on a workstation that
also has the native installation, and ``--profile reds`` the one handed to
the institute, cut to the corpora it bakes (:ref:`image-profiles`).

The inference runtime
*********************

The client does not build or download a model. Where you also serve the model
on this machine, the runtime is reconstructed from a pinned manifest rather
than from whatever is current:

.. code-block:: console

   $ scripts/bootstrap-runtime.sh --root ~/spearka-runtime --dry-run
   $ scripts/bootstrap-runtime.sh --root ~/spearka-runtime
   $ scripts/bootstrap-runtime.sh --root ~/spearka-runtime --verify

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
     - the client's tracked content: the launcher ``spearka-chat.sh``, rules,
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
     - the operator scripts: ``spearka-configure``, ``spearka-image``, the
       container build and launcher under ``scripts/docker/``, the version
       helper
   * - ``~/.config/spearka/``
     - the configuration directory (``SPEARKA_CONFIG_DIR``, else
       ``$XDG_CONFIG_HOME/spearka``): ``local.conf``, written by
       ``spearka-configure``; ``projects.json``, the corpus registry for
       **this** machine; ``capabilities.json``, its external capabilities
       (MCP providers, optional; ``SPEARKA_CAPABILITIES_FILE`` moves it); the
       ``active-*.conf`` choices
   * - ``~/.local/state/spearka/``
     - the state directory (``SPEARKA_STATE_DIR``, else
       ``$XDG_STATE_HOME/spearka``): everything a session accumulates,
       the retrieval index included; its contents are in
       :doc:`/operations/directory_layout`

The untracked files are the boundary between the platform and the machine.
Nothing machine-specific belongs in a tracked file — see
:ref:`Configuration reference <configuration>`.

``local.conf`` is generated rather than written by hand. From the
repository root:

.. code-block:: console

   $ . ./env.sh                 # puts scripts/ on PATH
   $ spearka-configure            # writes ~/.config/spearka/local.conf
   $ spearka-configure --check    # does it still match this machine?

``spearka-chat setup machine-config`` runs the same script.
``client/local.conf.template`` shows every setting, commented, and ends with
a complete example configuration; copied as ``local.conf``, it is the way to
fill the file by hand.

It finds the state directory, a ``spearka-private/`` tree beside the checkout
(whose knowledge a base image carries with ``--private``),
and the embedding host with the model revision both ends' caches agree on —
refusing to pin one they disagree on. A differing file is shown as a diff and
replaced only on confirmation, kept as ``local.conf.bak``; settings added
below its local-additions marker survive regeneration.  A ``local.conf``
without the generated header, such as the one ``spearka --install`` writes, is
kept whole below the marker.

The first launch from a checkout moves the machine files an older checkout
kept in ``client/`` to these two directories, once
(:ref:`persistent-state`).

Checking the installation
*************************

.. code-block:: console

   $ client/spearka-chat.sh --help          # the CLI, its flags and its settings

The test suite runs offline; :ref:`testing` gives the commands.

.. seealso::

   :ref:`Getting started <getting_started>` · :ref:`Model backends <backends>`
   · :ref:`Configuration reference <configuration>`
