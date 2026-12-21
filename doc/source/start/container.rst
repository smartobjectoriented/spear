.. _container:

=========
Container
=========

The container exists to hand the assistant to someone else: the :term:`harness`, its
dependencies and the embedder in one image, with — in a ``private`` image —
the building host's retrieval index, normative store and team knowledge as
well (:ref:`image-profiles`).  The recipient mounts their own checkouts and points it
at a model endpoint.

This chapter is for whoever **builds** the images: what goes in, how a
deployment's content gets there, and how an image is published.  To run a
published one, read :ref:`container_run`, the user's page, instead.

The image is defined in ``docker/``; the scripts that build, run and
publish it are in ``scripts/docker/``, and ``scripts/spearka-image`` drives them
(`Managing images`_).

.. list-table::
   :header-rows: 1
   :widths: 38 62

   * - File
     - Purpose
   * - ``docker/Dockerfile``
     - The image.  Do not build it by hand — see `Two build contexts`_.
   * - ``docker/entrypoint.sh``
     - Refuses to start on the two failures that are otherwise silent.
   * - ``docker/projects.docker.json``
     - The corpus registry, in **relative** paths.  *Generated* by
       ``spearka-tools gen-registry`` and not in the repository.
   * - ``docker/README.md``
     - A pointer to these pages, kept beside the ``Dockerfile``.
   * - ``scripts/spearka-image``
     - The operator's entry point: build, list, inspect, run, save, load,
       push, erase.
   * - ``scripts/docker/build.sh``
     - Builds, wrapping both contexts.
   * - ``scripts/docker/spearka-docker.sh``
     - Runs, deriving the mounts; drops every capability and sets ``no-new-privileges``.
   * - ``scripts/docker/push.sh``
     - Publishes, refusing a ``private`` image without ``--allow-push``.
   * - ``spearka-tools stage-*``, ``spearka-tools gen-registry``
     - What ``build.sh`` stages into its contexts.

Managing images
===============

Put the tree's commands on ``PATH`` once per shell, from the repository root:

.. code-block:: console

   $ cd ~/spearka && . ./env.sh

``scripts/`` goes on ``PATH``, and ``bin/`` at its end, but not
``scripts/docker/``: it holds a ``build.sh``, and a shell that has also
sourced another tree's ``env.sh`` with a ``build.sh`` of its own would then
have two.

Base and project: get, update and publish
-----------------------------------------

The tiered images — ``harness`` → ``base`` → ``project`` — have operator commands over ``build``, so that neither you nor a colleague has to
remember where an image lives or which flags built it.  Everything they need is
in ``local.conf`` in the configuration directory (``~/.config/spearka``,
:ref:`directory_layout`).

.. code-block:: console

   $ spearka-image get base            # pull from the registry, else load the shared tarball
   $ spearka-image run base --reds     # start a session against the model endpoint
   $ spearka-image update base         # rebuild from local.conf, refresh the tarball, try to push
   $ spearka-image update base --private DIR   # the same, with a base spearka-private's knowledge
   $ spearka-image get project         # base + a project's spearka-private
   $ spearka-image update project
   $ spearka-image publish             # refresh code and publish both tiers
   $ spearka-image pull project        # refresh an installed image

``get`` is idempotent: an image already present is left alone.  It tries the
registry first (``SPEARKA_REGISTRY_IMAGE``, the full repository path), then a
directory of tarballs a colleague can reach (``SPEARKA_SHARE_DIR``, default the
tree's parent), each named ``spearka-<tier>-<version>.tar.zst``.

``update`` **rebuilds only** — from the contents ``local.conf`` names
(``SPEARKA_BASE_CORPORA``, the corpora baked into the base, which
``build-tiered.sh base --base-corpora a,b`` overrides for one build;
``SPEARKA_PROJECT_CORPORA`` for the project, whose knowledge is the
``spearka-private/client/knowledge`` above the current directory) — then
refreshes that tarball and, if a registry is set, tries to push. A base
carries the harness's knowledge, and a base spearka-private's only when
``--private DIR`` names it (:ref:`knowledge_layers`).  Re-indexing a corpus is a separate, deliberate step
(`Refreshing the index`_): it takes hours, and a rebuild is not the place for
it.  ``update base`` builds the harness first if it is missing; ``update
project`` needs the base present and says so if it is not.

For a code-only change, run ``spearka-image publish`` on the Docker build
host. It uses the existing content images (or the installed images when
their content images are absent), rebuilds the harness layers once and
publishes both tiers to ``SPEARKA_REGISTRY_IMAGE``. It does not rebuild the
corpora, re-index them or refresh shared tarballs. Select a single tier
with ``publish base`` or ``publish project``. Missing or mismatched tiers
are errors; the existing private-image publication checks remain in force.
The two pushes are sequential, not atomic.

On a colleague's Docker host, ``spearka-image pull project`` always pulls the
current release tag and refreshes its local alias, even when that alias
already exists. ``pull base`` and ``pull all`` work in the same way.

A fresh checkout as a build host
--------------------------------

``update base`` stages from three machine-local things the repository does
not carry: the built programs in ``bin/`` (the staging tools are among
them), the corpus registry ``projects.json`` and the prebuilt index.
``scripts/bootstrap-buildhost.sh`` sets them up idempotently and says what
is still missing:

.. code-block:: console

   $ scripts/bootstrap-buildhost.sh                       # CMake build only
   $ scripts/bootstrap-buildhost.sh --full                # client/deploy/install.sh instead
   $ scripts/bootstrap-buildhost.sh --index-from DIR --projects FILE

The default builds the programs, which is enough to stage an existing
index; ``--full`` also builds ``llama-server`` and fetches the embedding
models, which building an index needs.  It embeds nothing: ``--index-from``
copies an index (another host's), and ``--projects`` a registry; otherwise
``spearka-chat corpus add --autoindex`` builds both.  ``--force``
reconfigures the build from scratch and lets ``--index-from`` replace an
existing index.  Then ``spearka-configure`` writes
``local.conf``, where ``SPEARKA_ENTITY`` and ``SPEARKA_BASE_CORPORA`` go.
Both ``publish`` and ``pull`` require the configured registry; neither
silently falls back to an archive. Start a new container after pulling,
using the same state directory and project checkout as before.

Changing the image settings
~~~~~~~~~~~~~~~~~~~~~~~~~~~

``spearka-image config`` reads and changes the settings the builds use, so
nobody edits ``local.conf`` by hand:

.. code-block:: sh

   spearka-image config                          # every setting, its value, its file
   spearka-image config base-corpora --rm linux       # the base's corpora
   spearka-image config base-corpora --add soo-ng-linux
   spearka-image config registry reds-gitlab.heig-vd.ch:5050/reds-general/spear/spear
   spearka-image config entity-registry reds-gitlab.heig-vd.ch:5050
   spearka-image config image spearka:0.7.0-project   # what the spearka launcher runs
   cd opencn-ng && spearka-image config project-corpora opencn-ng,opencn-ng-linux,opencn-usr

``base-corpora``, ``knowledge``, ``entity``, ``registry``, ``entity-registry`` and
``image`` are machine settings, written in ``~/.config/spearka/local.conf`` below the
local-additions marker, which ``spearka-configure`` keeps when it regenerates
the file.  ``project-corpora`` and ``project-name`` belong to the project and go in its
``spearka-private/local.conf``.  A corpus must be registered
(``spearka-chat corpus list``); ``--add``, ``--rm`` and ``--unset`` edit a value in
place.  ``spearka-image config --help`` lists the keys.

Project-specific configuration
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The machine's ``~/.config/spearka/local.conf`` keeps the shared settings, including
``SPEARKA_BASE_CORPORA``, the registry and archive directory. From a trusted
project root, the maintainer runs:

.. code-block:: sh

   spearka-init --project-corpora opencn-ng,opencn-ng-linux,opencn-usr
   # For an existing spearka-private/local.conf:
   spearka-init --refresh

The alias ``spearka-image init-project`` accepts the same options. The
initializer creates ``spearka-private`` with ``local.conf``, the project's
knowledge layer ``client/knowledge/`` (:ref:`knowledge_layers`), ``env.sh``, the standalone ``scripts/spearka`` launcher, its
``scripts/spearka-network-watch``, generated ``image.env``, and three scripts
for the people of the project: ``spearka-client-setup.sh`` (prepare a
workstation), ``spearka-knowledge-publish`` (share knowledge) and
``spearka-project-image`` (rebuild and publish the image). Existing
configuration and content are preserved. ``--refresh`` updates the
generated launch files, migrates the former flat script layout and moves
the former top-level ``rules.d``, ``skills``, ``benches``, ``projects.json``
and ``knowledge.sqlite3`` under ``client/knowledge/``, and merges a former
``engagement.env`` into ``local.conf``; conflicting copies or assignments are
refused. ``spearka-init --base DIR`` makes a base spearka-private anywhere, with a
commented ``local.conf``; a project is the tree whose ``spearka-private`` holds
``image.env`` beside its ``local.conf``. The environment entry point stays at
the project-private root; the registry reference and local tag follow the maintainer's
configuration. No personal credentials are copied. Distribute those files
with the project (only non-secret project settings).

A colleague needs Docker, the project checkout and access to the registry
and inference endpoint, not the SPEARKA source checkout:

.. code-block:: sh

   . spearka-private/env.sh
   spearka --pull

On a new workstation, ``spearka-private/scripts/spearka-client-setup.sh`` trusts
the registry (``spearka-private/registry-ca.crt``), logs in with the
colleague's own account and pulls the image first.  Subsequent ``spearka`` starts use the local image alias.  A ``spearka`` launcher
installed from a SPEARKA checkout, run inside the project, hands over to
``spearka-private/scripts/spearka`` and so runs the project's image
(``SPEARKA_NO_PROJECT_LAUNCHER=1`` keeps it general). The inference host
the project uses (``REDS_HOST``, and a default ``SPEARKA_REDS_KEY``) goes in
``spearka-private/local.conf``; the launcher reads ``~/.config/spearka/local.conf``
first, so a personal key set there wins. The first corpus in
``SPEARKA_PROJECT_CORPORA`` identifies the project root; override it with
``SPEARKA_PROJECT_TREE`` if needed. ``--image`` overrides the generated
image selection.

Sharing what a project learned
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The knowledge of ``spearka-private/client/knowledge`` reaches a colleague's
container with the project checkout: the session finds it above its
directory and reads it over the image's. Workspace knowledge travels the
same way, through ``spearka-private/client/knowledge/rag/knowledge.sqlite3``:

.. code-block:: sh

   spearka-knowledge-publish            # what would be published
   spearka-knowledge-publish --apply    # merge it into spearka-private/client/knowledge/rag/
   git add spearka-private/client/knowledge/rag/knowledge.sqlite3 && git commit

Only the active records of the project's corpora (``SPEARKA_PROJECT_CORPORA``) are
merged, from the state directory the launcher mounts; proposals stay with
their author.  The merge is the image's ``spearka-chat setup consolidate``, so
Docker is enough.  A container started on a tree holding that file merges it
over the image's common knowledge, in a session-local common state, without
a new image.

Updating the project image
~~~~~~~~~~~~~~~~~~~~~~~~~~

From the project tree, on a build host with a SPEARKA checkout
(``SPEARKA_SOURCE``, or ``spearka-image`` on the PATH):

.. code-block:: sh

   spearka-project-image                # build and publish the project image
   spearka-project-image --reindex      # re-embed the project's corpora first
   spearka-project-image --no-publish   # build only

A workstation without the build tools takes the published image with
``spearka --pull``.

Starting a new project without a SPEARKA checkout
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

A BASE image contains the common REDS resources and the standalone
initialization kit under ``/opt/spearka/bootstrap``. A colleague with Docker
and registry access can initialize a new project directly from that image:

.. code-block:: sh

   cd /path/to/new-project
   IMAGE=registry.example/spearka:<version>-base
   docker pull "$IMAGE"
   docker run --rm --user "$(id -u):$(id -g)" \
       -v "$PWD:/project" -w /project \
       --entrypoint /opt/spearka/bootstrap/scripts/spearka-init \
       "$IMAGE" --image "$IMAGE"
   . spearka-private/env.sh
   spearka

The initializer runs without Docker access inside the container and writes
only the mounted project. The generated image reference points to the BASE
image, not a project image that does not yet exist. Personal inference
credentials remain in the host configuration. Register and index new
corpora using the usual SPEARKA commands; the initial directory is not
itself a prebuilt index. The project's knowledge layer is read over the
image's on every request.

The same kit is carried by PROJECT images. For an existing project,
distribute its actual ``spearka-private`` directory alongside the matching
project image. This directory is the editable project source of truth.
The image contains the selected, staged resources, not necessarily every
file of the original private tree. Running the kit against a PROJECT
image can create or refresh launch files, but cannot recover omitted
project-specific files. Do not package machine-local credentials or
arbitrary private files into an image merely to reconstruct that directory.

The kit is part of the CODE layer. Adding or updating it requires a code
refresh of the published base and project images, not rebuilding indexes.

Project builds locate the nearest such file
from the current directory, including subdirectories, and source it after
the machine settings. The project's private tree is selected automatically
and explicit build flags take precedence. The file is trusted Bash code.

For example, OpenCN-NG can use:

.. code-block:: sh

   # ~/opencn/opencn-ng/spearka-private/local.conf
   export SPEARKA_PROJECT_CORPORA=opencn-ng,opencn-ng-linux,opencn-usr
   # Optional distinct project image identity:
   #export SPEARKA_PROJECT_NAME=opencn-ng

The base and project indexes are separate physical vector stores, under the
image's knowledge directory: ``/opt/spearka/client/knowledge/index/base``
(``SPEARKA_SHIPPED_DB_PATH``) and ``index/project`` (``SPEARKA_PROJECT_DB_PATH``).
A project build exports only its own selected collections and inherits
the base's registry and index. At runtime collection lookup prefers the
personal store, then the project, then the base; the existing ranking
fusion operates across all available corpora. Old single-store images
remain readable. The launcher uses separate content-keyed Docker volumes,
so code-only updates and project switches do not copy the base index again
or delete other projects' volumes.

Index staging (``spearka-tools stage-index``) copies only the selected collections of
the native vector store (:ref:`vector-store`), their records and their graphs
as they are: it never opens the source for writing and never recomputes an
embedding. Stop index writers before building; an active writer or a source
that changes during the copy is refused, and a staged store that fails its
integrity check is removed. An index written by the former ChromaDB
implementation is not a vector store and cannot be staged: rebuild it first.
Progress is printed during the expensive export phases. An existing base
can be reused; only the project image must be rebuilt to adopt the split.

From that checkout, run ``spearka-image build project`` or
``spearka-image update project``. Corpora must already be registered and
indexed on the build host. Base and harness builds remain machine-wide.

Project-tier image operations and a default ``build code`` select the
configured project name without changing the machine registry policy.
Without a name, the historical ``spearka:<version>-project`` tag remains.
Set a unique ``SPEARKA_PROJECT_NAME`` for each project sharing a build host
or registry: local and registry tags become ``<version>-project-<name>``
and the shared archive becomes ``spearka-project-<name>-<version>.tar.zst``.
An explicit ``--tag`` is a one-off build override. Use
``spearka-image run project`` or the explicit image tag with ``spearka --image``
to run a named image.

The lower-level ``build`` commands, and the flat ``public``/``reds``/``private``
profiles, follow.

.. code-block:: console

   $ spearka-image build private               # spearka:<version>-private
   $ spearka-image build private --bake so3,so3-doc
   $ spearka-image build private --knowledge so3      # common state, see below
   $ spearka-image build public                # spearka:<version>-public
   $ spearka-image list                        # profile and label of each
   $ spearka-image inspect private
   $ spearka-image run private -- --auto       # spearka-docker.sh options, then -- harness args
   $ spearka-image save private                # -> spearka-private.tar.zst
   $ spearka-image load spearka-private.tar.zst
   $ spearka-image push ghcr.io/<org>/spearka:<version>-public
   $ spearka-image erase private [--cache]     # or public, all, a tag

A profile names the tag ``build.sh`` gives by default,
``spearka:<version>-<profile>``, where the version is the release the tree is
(``scripts/spearkaversion.sh``: the latest ``v*`` tag, else the fallback the
release sets, such as ``0.6.0``);
anything containing a ``:`` is taken as a tag.  ``spearka-image`` decides nothing the scripts under it
would not: ``build.sh`` still decides what a profile may carry and ``push.sh``
still refuses a ``private`` image without ``--allow-push``.

``erase --cache`` also prunes the build cache.  Removing a ``private`` image
does not remove the layers it was built from — the licensed documents and
customer trees it copied stay in the cache until that is pruned.

Daily use
=========

.. code-block:: sh

   spearka-docker --reds --auto        # what `spearka-chat --reds --auto` does

``spearka-docker`` is ``scripts/docker/spearka-docker.sh`` linked onto ``PATH``
beside ``spearka-chat``.  Its own options are ``--reds``, ``--endpoint URL``,
``--state DIR`` and ``--mount DIR``; everything else is passed to the harness
unchanged.  It runs the ``private`` image of this machine,
``spearka:<version>-private`` (``SPEARKA_IMAGE`` names another), and needs the
native installation beside it.  It reads the registry from the configuration
directory and binds ``projects.json`` read-write over
``/opt/spearka/client/projects.json``, so that ``/corpus add`` declares a tree
on this machine (``SPEARKA_DOCKER_REGISTRY_MOUNTS=0`` binds it read-only).
Three things the runner does that the
native launcher does not have to:

**The SSH tunnel stays on the host.** ``--reds`` opens it exactly as
``spearka-chat.sh`` does, reading the same ``REDS_*`` settings of ``local.conf``, then hands the
container ``SPEARKA_API_BASE=http://127.0.0.1:8082/v1``.  Putting the tunnel
inside would mean shipping the keys and ``~/.ssh/config`` into an image meant
to be handed around; ``--network host`` makes ``127.0.0.1`` the same thing on
both sides anyway.

**Every tree is bound at its own absolute path.**  The harness runs its tools
in the cwd, whatever the corpus (:doc:`/using/retrieval`), and build systems
record absolute paths — CMake caches, BitBake stamps, toolchain locations — so
a tree mounted elsewhere builds against compilers that are not there.  An
identity mount keeps both working, and the host cwd needs no translation: it is
passed as the container's working directory unchanged.  This is the
workstation mode; a colleague without the repository mounts under ``/corpora``
instead (:ref:`container_run`).

**Session state is written outside the image**, as the host user.  History,
:term:`workspace knowledge`, trajectories and the audit trail accumulate; ``docker run --rm``
would throw them away, and a container running as root would leave them
owned by root and unreadable to the harness running natively.  The default is
``~/.local/state/spearka`` (the programs' own), mounted on ``/state``, overridable with ``--state DIR`` or
``SPEARKA_STATE_DIR``; a former ``~/.spear/state`` is moved there when that
place is still free.  What that directory holds is listed in
:doc:`/operations/directory_layout`; evidence kept inside the image would be
lost with the container that produced it.

External capabilities are not baked: ``capabilities.json`` is a machine's own
file, and the MCP servers it starts must exist where the harness runs. A
container that needs them is given the file through a mount and
``SPEARKA_CAPABILITIES_FILE`` (:ref:`capabilities`).

What is baked, and what is not
==============================

.. list-table::
   :header-rows: 1
   :widths: 30 16 54

   * - Content
     - Where
     - Why
   * - harness (``/opt/spearka/bin``)
     - image
     - built in the image from the checkout, reproducible
   * - embedder: ``llama-server`` (CPU build) and the GGUF model
       ``BAAI/bge-m3``
     - image, 1.2 GB
     - fetching them on first run is a surprise on a machine that may have no
       Hugging Face access at all
   * - browser: SPEARKA Chrome's embedded Playwright, the extension and its
       pairing host (``/run/spearka-browser``)
     - every image
     - built from the reviewed source tree; nothing is downloaded at launch,
       and ``spearka`` extracts the extension for the user's Chrome
   * - the libraries a QEMU built on the host links, ``mtools``,
       ``bubblewrap``
     - every image, 317 MB
     - a session runs the project's simulator, not only its build; QEMU itself
       is the project's, from its mounted tree
   * - vector index
     - ``private`` image *if the building host has one*; as large as what
       the host indexed, several GB
     - re-indexing takes hours *and* needs every corpus tree present — the one
       thing a newcomer does not have
   * - knowledge (rules, skills, benches), notes corpus
     - image *if present*
     - a deployment's own content; see below and :ref:`knowledge_layers`
   * - common corpora
     - image
     - the base's corpora, cross-cutting API references among them (such as
       the musl header snapshot of ``scripts/refresh-musl-headers.sh``),
       attached to every session without duplicating them into each project
       index
   * - source trees
     - **mounted**
     - working copies that change daily; an image would be stale the next
       morning
   * - model weights
     - **neither**
     - the harness talks to an endpoint, it does not host a model

Two build contexts
==================

``build.sh`` passes two main ones, and the reason is size:

``.`` (default) → ``client/``
   Harness code.  Narrow on purpose: a wider context would be re-transferred
   on every build and would invalidate the embedder layers.

``repo`` (named) → the repository root
   The sources the build stage compiles (``CMakeLists.txt``, ``cmake/`` and
   ``src/``), the pinned ``manifest.json`` and
   scripts the ``llama-server`` and embedding-model stages use, ``corpora/``,
   ``docker/entrypoint.sh`` and the generated ``docker/projects.docker.json``
   are taken from it.  A named context is
   fetched lazily — BuildKit transfers only the paths actually ``COPY``-ed — so
   pointing it at a tree that also holds model weights costs nothing.

The index and the other optional inputs are named contexts of their own
(`The optional inputs`_).

A bare ``docker build`` therefore fails on the missing ``--from=repo``.

.. _optional-build-inputs:

The optional inputs
===================

Three of the things the image would like to carry are **not in the
repository, or not all of them**: the retrieval index is built on the host,
in its state directory; the harness's knowledge (``client/knowledge``)
ships with its READMEs alone; the shared notes corpus is a deployment's own.
Each is a named context of its own, resolved by ``build.sh``: the
environment variable when there is one, else the default below, else an
**empty directory** — so a clean clone builds an image that simply carries
less.

.. list-table::
   :header-rows: 1
   :widths: 16 30 54

   * - Context
     - Override
     - Default
   * - ``index``
     - ``SPEARKA_INDEX_DIR``
     - ``SPEARKA_DB_PATH``, else ``<state>/vector-store``
   * - ``knowledge``
     - —
     - ``client/knowledge``
   * - ``notes``
     - ``SPEARKA_NOTES_DIR``
     - ``claude/``

``build.sh`` prints which of the three it found and which it did not, so an
image that carries less says so at build time rather than at the first
question.  An empty context still creates the directory, so the harness finds
an empty directory rather than no directory. A base spearka-private's knowledge
is the tiered build's (``build-tiered.sh base --private DIR``), not this
one's.

Two further contexts are **staged** rather than pointed at, because neither is
a directory that happens to be in the right shape already: the normative store
is filtered per document, and the corpus trees are a named subset of a
registry that may run to hundreds of gigabytes.

.. _image-profiles:

Three profiles
==============

An image that carries a normative store is one somebody can be handed. What it
may carry is decided per build, and the default is the one that is safe to give
to anyone.

.. code-block:: console

   $ scripts/docker/build.sh --profile public
   $ scripts/docker/build.sh --profile reds --bake so3,so3-doc,acme-firmware
   $ scripts/docker/build.sh --profile private --bake so3,acme-firmware

.. list-table::
   :header-rows: 1
   :widths: 20 80

   * - Profile
     - What it carries
   * - ``public``
     - only normative documents that declare themselves ``PUBLIC``; of the
       knowledge and the notes only the files the repository tracks; no
       retrieval index (it holds chunks of every corpus on the host) and no
       baked tree or workspace knowledge (``--bake`` and ``--knowledge`` are
       refused). Anything withheld is printed as
       ``WITHHELD``. Labelled ``redistributable=true``.
   * - ``reds``
     - for the people of one institute, who have none of the trees: the
       corpora ``--bake`` names (required), of the index only their
       collections, of the harness's knowledge only what their scopes admit
       (a rule scoped to an absent corpus, a skill written for a customer,
       stay out), ``PUBLIC`` normative documents and those licensed to reds
       (without their PDF), no notes corpus. The
       build prints ``LEFT OUT`` beside each thing it cut. Labelled
       ``redistributable=false``: it goes to the institute's registry, and
       ``push.sh`` refuses any other without ``--allow-push``.
   * - ``private``
     - everything the building host has, licensed documents and the original
       PDFs included where the store retained them. Labelled
       ``redistributable=false``.

A licensed document goes into the image of whoever holds its licence, and
into no other. The licensee is recorded in the document's manifest, by
``/standard license <id> <revision> <licensee>`` or ``--licensed-to`` at
ingestion:

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Licensed to
     - Carried by
   * - ``reds``
     - a ``--profile reds`` image, and a tiered base built with
       ``SPEARKA_ENTITY=reds`` (which is then labelled
       ``redistributable=false``)
   * - a project, e.g. ``opencn-ng``
     - the tiered project image whose ``spearka-private/local.conf`` sets
       ``SPEARKA_PROJECT_NAME=opencn-ng``, on top of its base
   * - nobody said
     - a ``private`` image only

The original PDF never travels this way, and a ``public`` image never carries
a licensed document whoever holds it.

Which document is which is **never a list kept in this repository**. Every
ingested document already records ``source_origin`` and ``raw_pdf_retained``
in its manifest, and ``spearka-tools stage-standards`` reads them. A list here would have
to name a customer's standard in order to exclude it, would go stale on the
next ingestion, and would leave the whole decision one forgotten edit away from
shipping a licensed document. A manifest that declares nothing is treated as
licensed.

.. important::

   The active binding travels only if the document it names travelled. A
   binding pointing at an absent store is worse than none: the session opens
   looking bound and answers from nothing. Where the image carries exactly one
   document, the entrypoint binds it at startup — through the harness, so the
   fingerprints are computed rather than fabricated.

Baking the trees
================

``--bake`` copies named registered corpora **into** the image, at the paths the
generated registry already resolves them to. Nothing is baked by default, and a
bind mount on ``/corpora`` still shadows whatever was — so a workstation keeps
working from its own checkouts, and only the handed-over container relies on
what is inside.

A baked corpus must be registered **and indexed on the host first**. The image
ships the index; a tree whose collection is absent answers with no retrieval at
all, which is the whole reason the tool exists.

.. code-block:: console

   $ spearka-chat corpus add acme-firmware ~/src/acme-firmware
   $ spearka-chat corpus reindex acme-firmware
   $ scripts/docker/build.sh --profile private --bake so3,acme-firmware

When ``--bake`` is used the image's registry is restricted to what the image
actually carries. Otherwise the recipient opens the container to a list of
corpora they do not have and cannot get.

.. _common-state:

Common and local state
======================

An image carries a **common state**, ``/opt/spearka/common``, that everyone who
runs it reads and nobody writes: the normative store and, when the build is
asked for it, the workspace knowledge of named projects. Each user keeps their
own state in the directory mounted on ``/state``, where everything a session
writes goes.

.. code-block:: console

   $ spearka-image build private --knowledge so3,so3-doc
   $ spearka-image build private --knowledge all

Only **active** records travel, each at its current version: proposals nobody
accepted, revoked records and the earlier wording of an amended one stay with
the user who built the image. Knowledge of an unregistered tree never travels,
since it is named after a path on the building host. A recipient's record
follows the project by its registered name, so the project must be registered
under the same name in the image's registry.

A user's change to a common record (revoking it, amending it, or the record
going stale because their tree differs from the builder's) is copied into
their own state and shadows the common one there; the image is not changed.
Shipping new knowledge is a new build.

Consolidating
-------------

The team keeps its common store on the building host, in the directory
``SPEARKA_COMMON_STATE_DIR`` names (``local.conf`` is the place to set it), and
``--knowledge`` ships from it; without one, the builder's own store is
shipped. ``spearka-consolidate`` merges users' stores into it, so that what each
of them learns reaches everyone at the next build:

.. code-block:: console

   $ spearka-consolidate ~/.local/state/spearka/knowledge.sqlite3 alice.sqlite3
   $ spearka-consolidate ~/.local/state/spearka/knowledge.sqlite3 alice.sqlite3 --apply
   $ spearka-image build private --knowledge so3

A user's store is ``knowledge.sqlite3`` in their state directory: the one
mounted on ``/state`` for a container, ``~/.local/state/spearka`` on a
workstation. Without ``--apply`` the command only reports.

.. list-table::
   :header-rows: 1
   :widths: 26 74

   * - Outcome
     - When
   * - ``added``
     - an active record the common store does not have
   * - ``updated`` · ``revoked``
     - a common record the user amended, accepted or revoked; the common store
       takes it with its history
   * - ``duplicate``
     - the same fact, already common under another id
   * - ``conflict``
     - not merged: a common record changed since the user copied it, or a new
       fact that contradicts an active common one. Settle it in either store
       and run again; the command exits 1 while any remains
   * - ``skipped``
     - a proposal (the user accepts it first), or a record stale in the
       user's tree only

Knowledge describes the building host's trees, customer code included, so
``--knowledge`` needs ``--profile private``.

A deployment's own content, and how it gets in
==============================================

A deployment keeps what is specific to it **outside the checkout**: its
knowledge in a spearka-private tree (:ref:`knowledge_layers`), the trees it
works on and the normative documents it answers from. ``local.conf``, in the
configuration directory (``~/.config/spearka``), says where the state, the
index and the notes live, and it is read by the launcher, by ``env.sh`` and
by the build scripts.

Everything therefore reaches an image by one of three routes, and none of them
is a second repository:

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - What
     - How it gets in
   * - knowledge (rules, skills, benches)
     - the harness's ``client/knowledge`` (:ref:`optional-build-inputs`); a
       base spearka-private's with ``build-tiered.sh base --private DIR``; a
       project's from its tree (:ref:`knowledge_layers`)
   * - the normative store
     - staged per document by profile (:ref:`image-profiles`)
   * - the corpus trees
     - ``--bake``, once each is registered and indexed on the host
   * - workspace knowledge
     - ``--knowledge``, as the image's common state (:ref:`common-state`)

There is no second image
------------------------

A deployment's private material is *content*, not an application: there is no
harness in it, nothing to execute, and so nothing to build an image around. It
is not packaged separately — it is what makes a ``private`` image a
private image.

Start to finish, on the machine that has the content:

.. code-block:: console

   $ spearka-chat corpus add acme-firmware ~/src/acme-firmware   # register…
   $ spearka-chat corpus reindex acme-firmware              # …and index
   $ scripts/docker/build.sh --profile private --bake so3,acme-firmware

What the build reports is what the image carries:

.. code-block:: text

   settings  ~/.config/spearka/local.conf
   knowledge …/client/knowledge
   standards <licensed document>  (LICENSED_STANDARD)
   standards bound on open: <licensed document>
   corpora   acme-firmware -> /corpora/…

The recipient opens a container already bound, with the rules, the skills, the
index and the trees, and nothing to mount.

.. note::

   The variables that *build* a corpus rather than use one — the path to a
   source PDF, the working tree a pilot drives — are deliberately **not**
   baked. They name host paths that do not exist in a container, and the
   corpus they produce is already inside it. They belong on the machine that
   builds the image, not in what is handed over.

Publishing, and not publishing
==============================

.. code-block:: console

   $ docker tag spearka:<version>-public ghcr.io/spearka/spearka:<version>-public
   $ scripts/docker/push.sh ghcr.io/spearka/spearka:<version>-public
   $ scripts/docker/push.sh reds-gitlab.heig-vd.ch:5050/<group>/spearka:<version>-reds
   $ scripts/docker/push.sh ghcr.io/someone/spearka:<version>-reds                  # refused
   $ scripts/docker/push.sh <private-registry>/spearka:<version>-private            # refused
   $ scripts/docker/push.sh --allow-push <private-registry>/spearka:<version>-private

A ``public`` image goes to the GitHub container registry of the project, where
:ref:`container_run` tells colleagues to pull it from.  A ``reds`` image goes
to the institute's own registry, ``reds-gitlab.heig-vd.ch`` unless
``SPEARKA_REDS_REGISTRY`` names another host: the image name must start with
that host, or the push is refused without ``--allow-push``.  A ``private`` image goes only
to the private registry of the organisation that owns its content; where that
is, and how its users run it, is documented with that content, not here.

The guard reads the **label**, not the tag. A tag gets retyped, shortened and
reused; a label travels with the bytes through ``docker save``, a registry and
back. An image not built by ``build.sh`` carries no label at all and is refused
rather than guessed at.

.. warning::

   ``--allow-push`` on a private image is a decision about a licence and a
   contract, not about a registry: it puts a licensed corpus and a customer's
   source on that registry's infrastructure, under whatever access policy it
   has today. It costs a deliberate word for that reason.

.. _relative-corpus-paths:

Relative corpus paths
=====================

``projects.docker.json`` is **build output**: ``spearka-tools gen-registry``
derives it from this machine's ``projects.json`` (in the configuration
directory) on every build, and it is gitignored.  A committed copy would be a
published map of one developer's disk — corpus names, federations and the
collection hash of each — and stale the moment a corpus was added.  A clone with no ``projects.json`` gets an empty registry and an image
that registers nothing, which is the honest answer: the operator registers
their own trees.  The one registry the repository carries by hand is
``client/projects.example.json``, and it is a template.

It registers every corpus **relative** to ``SPEARKA_CORPUS_ROOT`` (``/corpora``
in the image), where a workstation registry uses absolute paths under the
operator's home.  That is what makes one
image work for someone whose checkouts live elsewhere;
``corpus_registry_resolve_corpus_path()`` leaves absolute paths untouched, so a workstation
registry works unchanged (:doc:`/using/retrieval`).

A tree the host does not have is not an error.  The entrypoint prints what
resolved and what did not, at startup, rather than letting a missing corpus
surface three questions later as an empty retrieval.

Mounts are derived, not listed
==============================

``spearka-docker.sh`` computes its binds from the registry itself: one per
registered corpus, plus the repository and the current working directory,
dropping any path already inside another, each at its own absolute path.
``/usr/local/bin`` and ``/opt/toolchains`` are added read-only, for the
cross-toolchains, and ``--mount DIR`` adds a tree a build needs that is not a
corpus.  A corpus added to the registry is therefore mounted without touching
the script.  ``spearka``, the launcher of a published image, binds the trees of
the machine's registry the same way, at their own paths, and the registry
with them (:ref:`machine_corpora`).  The repository is mounted whole and read-write, so anything kept
inside the checkout — model weights included — is visible to the container.

.. _container-security-opts:

Privileges and limits
=====================

.. code-block:: text

   --cap-drop ALL --security-opt no-new-privileges --user <uid>:<gid>
   --memory <M> --memory-swap <M> --pids-limit <N> --cpus <C>

The harness runs every authorized command directly inside the container, so
the container's rights are the commands' rights (:ref:`isolation`).  No Linux
capability is kept, a setuid binary cannot raise them, and every process runs
as the user, whose files keep their ownership in the mounted trees.

The limits bound the container as a whole — the harness, the vector index it
maps and every command — and ``--memory-swap`` equal to ``--memory`` leaves
no escape into swap.

QEMU runs in these bounds, by emulation.  ``bwrap`` does not: Docker's default
profiles refuse the namespaces it creates.  A script confines a program there
with Landlock and seccomp, which need no privilege.

``spearka-docker.sh`` reads ``SPEARKA_DOCKER_MEMORY``,
``SPEARKA_DOCKER_PIDS``, ``SPEARKA_DOCKER_CPUS``, ``SPEARKA_DOCKER_NETWORK`` and
``SPEARKA_DOCKER_ARGS`` like the ``spearka`` launcher (:doc:`/using/configuration`).

Refreshing the index
====================

The baked index is a snapshot.  Re-index on the workstation, then rebuild:
the index (``vector-store/`` in the state directory) is copied late in the ``Dockerfile``, so only that layer and
the ones after it are rebuilt.

.. code-block:: sh

   spearka-chat corpus reindex NAME   # updates ~/.local/state/spearka/vector-store
   scripts/docker/build.sh --profile private

Design rationale: retrieval stays in the client
================================================

This section records a design decision rather than a procedure.

The obvious economy is to move the embedder and the index onto the machine
that already serves the model, and keep a thin client here.  It was costed and
declined; the numbers are worth keeping, because the idea comes back every
time someone looks at the image size.

What it would save, measured on a development workstation when the embedder
still ran in-process on PyTorch (the Python implementation; the GGUF models
``llama-server`` now serves are about 1.2 GB, which changes the sizes below but
not the reasons):

.. list-table::
   :header-rows: 1
   :widths: 60 40

   * - Removed from the local install
     - Size
   * - the PyTorch embedding stack
     - 4.0 GB
   * - the bge-m3 weights
     - 4.3 GB
   * - the vector index (grows with what is indexed)
     - ~5 GB
   * - **total**, leaving ~0.2 GB of client
     - **~13 GB**

The image would fall from 17.1 GB to roughly 5 GB, and the ten-second embedder
load on the first query of a session would disappear, since the model would
stay resident server-side on a GPU.  Latency is not the objection: a round trip
through the SSH tunnel that is already open measures **17 ms**, against ~100 ms
for a local CPU embedding.  (The offload worker, ``spearka-embed-server``,
could not be used as it stands: it serves one request per SSH invocation,
**350 ms**, which is right for indexing tens of thousands of chunks once and
wrong for three embeddings a turn (:doc:`/using/retrieval`).  It would need a
persistent service behind the tunnel.)

It was declined for three reasons, in increasing order of weight:

* **It ends offline operation.**  Retrieval is what makes answers about a
  project reliable (:ref:`retrieval-measured-effect`).  Making it require a VPN and a reachable GPU host means a
  session on a train is not a degraded session, it is a different assistant.
* **It empties the container of its purpose.**  The image exists so that
  retrieval works the moment it starts, on a machine that may have no Hugging
  Face access at all.  A 5 GB image that needs a tunnel to answer anything is a
  different product, not a smaller one.
* **A GPU host is often a shared login.**  Collections are named from the
  corpus's absolute path, so two people indexing the same path under one
  account would write into the same collection.  Fixing that means per-user
  prefixes and a shared vector store on a filesystem other users already fill.

The work itself is small -- about a day: a retrieve endpoint doing embedding
and query in one round trip, a second port forward in ``spearka-chat.sh``, the
vector-store call sites and the embedding ones.  Cheapness was never
the question.

Source-backed sessions and supervision
======================================

A packaged image session runs its installed code. The source-backed launcher
copies the current checkout into a content-addressed code snapshot and uses
the image's libraries and content. A running session does not hot-reload
changes. The optional authenticated session bridge and local supervisor
operate on real worker sessions; see :doc:`/using/supervision`.
