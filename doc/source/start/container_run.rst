.. _container_run:

==================
Running the images
==================

This chapter is for a colleague who has **never built SPEARKA** and wants to use
it: pull the image, give it your checkouts and a model endpoint, and start
asking.  How the image is made is in :ref:`container`; nothing here needs it.
At the institute, skip to `Running the institute images`_: they bring their
own trees and index.

What you need
=============

* **Docker** (Engine 24 or later), able to run as your user.
* **The checkouts you want to ask about.**  The public image knows the SO3
  family of trees — ``so3``, its documentation, ``u-boot``, ``avz``, ``qemu``,
  ``atf`` and the libraries vendored under ``so3/usr`` — and expects them where
  `Laying out your checkouts`_ says.
* **A model endpoint**: any OpenAI-compatible server (``llama-server``, vLLM…)
  reachable from your machine.  The image does not contain a model.  The
  Anthropic API can answer questions and normative requests, but changes run
  on the :term:`coding core`, which needs an OpenAI-compatible endpoint.

Getting the image
=================

A release may publish a public image on the GitHub container registry; the
package's tags say which releases have one:

.. code-block:: console

   $ docker pull ghcr.io/spearka/spearka:<version>-public

``<version>`` is the release you want.  The image is labelled
``redistributable=true``: you may pass it on.

**At the institute**, the images live in the institute's own GitLab
registry and are for its members.  Each release publishes two of them:

``<version>-base``
   the shared trees (the SO3 family, the Linux kernels, the standards…),
   their retrieval index and the rules written for them;

``<version>-project``
   the base and the trees of one project, with its ``spearka-private``
   (:ref:`container`).

Log in with your GitLab account (a personal access token with the
``read_registry`` scope as the password) and pull:

.. code-block:: console

   $ docker login reds-gitlab.heig-vd.ch:5050
   $ docker pull reds-gitlab.heig-vd.ch:5050/reds-general/spear/spear:<version>-base

Both are labelled ``redistributable=false``: they stay within the institute.
A checkout of your own mounted at ``/corpora`` shadows the baked copy of the
same tree, so you can work on your branch and keep the index.

.. _container_run_reds:

Running the institute images
============================

The institute images carry the trees, their index and the rules, so there is
nothing to lay out and nothing to index: the steps below are all of it.  What
it does not carry is a model, which the institute serves on its GPU host; the
container reaches it through an SSH tunnel you open on your machine.

1. **Access.** Be on the HEIG-VD VPN, and have an SSH key authorised on the
   inference host's account (ask whoever administers it, giving them your
   ``~/.ssh/id_reds.pub``).  The host has a low ``MaxAuthTries``: always name
   the key and ``IdentitiesOnly``, or ssh is disconnected before it offers the
   right one.

2. **Pull** the image, as above.

3. **Get the launcher.** ``spearka`` needs only docker, ssh and curl; it
   opens the tunnel, mounts your state and runs the image.  It is in the
   repository under ``scripts/docker/``, and inside the image; ``--install``
   copies it to ``~/.local/bin`` and writes ``~/.config/spearka/local.conf``
   with the image's name, so that ``spearka`` alone is enough afterwards:

   .. code-block:: console

      $ IMAGE=reds-gitlab.heig-vd.ch:5050/reds-general/spear/spear:<version>-base
      $ docker run --rm --entrypoint cat $IMAGE /opt/spearka/spearka > /tmp/spearka
      $ bash /tmp/spearka --install --image $IMAGE

4. **Run** it on the corpus you want to work in, by its path under
   ``/corpora``.  The tunnel to the inference server (port 8010 there, 8082
   here) is opened the first time and reused while it lasts; the image prints
   the corpora it found and the standard it bound, then opens the chat.

   .. code-block:: console

      $ spearka --reds <account>@<inference host> --key ~/.ssh/id_reds \
            --corpus opencn/opencn-ng --ask
      $ spearka --list                       # every corpus and its path

   What does not change from one run to the next goes in a configuration
   file rather than on every command line: ``~/.config/spearka/local.conf``
   (``$SPEARKA_CONFIG_DIR/local.conf`` when that is set), one shell
   assignment per line.  ``REDS_HOST`` and ``SPEARKA_REDS_KEY`` there
   save the two options above, ``SPEARKA_IMAGE`` saves ``--image``.

   To go from one image to another, give each a short name there and pass it
   to ``--image``; without the option, ``SPEARKA_IMAGE`` or the project's own
   image is taken:

   .. code-block:: console

      $ cat ~/.config/spearka/local.conf
      SPEARKA_IMAGE_ACME=<registry>/spearka:<version>-acme
      SPEARKA_IMAGE_BETA=<registry>/spearka:<version>-beta
      $ spearka --image acme
      $ spearka --image beta

   A project's own settings sit in its ``spearka-private/local.conf``, read
   by the project's launcher after the personal file: ``REDS_HOST`` there
   names the project's inference host, ``SPEARKA_REDS_KEY`` (set with
   ``:=``) only a default key that a personal one overrides, and
   ``SPEARKA_IMAGE`` an image other than the one ``spearka-private/image.env``
   names.  The registry's ``registry-ca.crt`` sits beside them when the
   certificate is a site's own, so that a clone of the project is all it
   takes.  Steps 2 and 3 are then one command, to run again to update the
   image, and the project's launcher runs its image:

   .. code-block:: console

      $ cd <project>
      $ spearka-private/scripts/spearka-client-setup.sh
      $ . spearka-private/env.sh
      $ spearka

   It trusts the certificate, logs in with your own account
   (``SPEARKA_REGISTRY_USER`` and ``SPEARKA_REGISTRY_PASSWORD`` from the
   environment, else asked), pulls the image and installs the launcher.
   Nothing of the project is copied to ``~/.config/spearka``: the launcher
   reads ``spearka-private/local.conf`` on every start.

   Without the launcher, the same run by hand:

   .. code-block:: console

      $ ssh -o IdentitiesOnly=yes -i ~/.ssh/id_reds -N -f \
            -L 8082:localhost:8010 <account>@<inference host>

      $ mkdir -p ~/.local/state/spearka
      $ docker run --rm -it \
            --cap-drop ALL --security-opt no-new-privileges \
            --memory 16g --memory-swap 16g --pids-limit 4096 \
            --network host \
            --user "$(id -u):$(id -g)" \
            -e SPEARKA_API_BASE=http://127.0.0.1:8082/v1 \
            -e SPEARKA_MODEL_NAME=qwen4 \
            -e SPEARKA_STATE_DIR=/state -e HOME=/state/home \
            -v ~/.local/state/spearka:/state \
            -w /corpora/opencn/opencn-ng \
            reds-gitlab.heig-vd.ch:5050/reds-general/spear/spear:<version>-base --ask

   Docker is what bounds and confines the commands (:ref:`isolation`).  The
   launcher gives the container three quarters of the machine's memory;
   ``SPEARKA_DOCKER_MEMORY`` in the configuration file names another bound, and
   the other ``SPEARKA_DOCKER_*`` variables change the rest
   (:doc:`/using/configuration`).

   git works in the container as on the host, every command included
   (:doc:`/harness/security_model`): when ``SSH_AUTH_SOCK`` names your
   ssh-agent, the launcher binds its socket at ``/run/spearka/ssh-agent.sock``
   (no private key is ever mounted) and your ``~/.ssh/known_hosts`` read-only,
   for ``GIT_SSH_COMMAND`` to trust; a host it does not know is accepted on
   first use into the state's home.  Your ``git config --global`` ``user.name``
   and ``user.email`` become ``GIT_AUTHOR_*`` and ``GIT_COMMITTER_*`` unless
   your environment sets them.  ``SPEARKA_DOCKER_SSH_AGENT=0`` keeps the agent
   out.  With a GitLab token configured (``client/GITLAB.md``), git over HTTPS
   to that GitLab authenticates with it.

   The paths under ``/corpora`` are those of the building machine, relative to
   its home: ``opencn/opencn-ng`` (and ``opencn/opencn-ng/linux/usr``),
   ``soo/so3/so3``, ``soo/so3/doc``, ``sye/sye_sol``,
   ``pos/pos_sol/so3`` and so on; ``spearka --list`` prints them all.

5. **Work on your own checkout** rather than the baked copy: mount it at the
   same path, and it shadows the copy while the index keeps serving.

   .. code-block:: console

      $ spearka --reds <account>@<inference host> --key ~/.ssh/id_reds \
            --mount ~/opencn/opencn-ng:opencn/opencn-ng --corpus opencn/opencn-ng --ask

   The index describes the baked revision; after large changes to your tree,
   ``/reindex`` inside the session rebuilds its collection into your state
   volume, on the CPU (minutes for a small tree, an hour for a large one).

6. **Open a shell on your own tree** instead of starting a session at once:
   run the launcher from the tree, with no harness argument.

   .. code-block:: console

      $ cd ~/src/my-checkout && spearka
      SPEARKA image, in /corpora/<path of the corpus>
        corpus      <corpus name>
        spearka-chat  SPEARKA on this tree (--ask, --safe, --auto)
        spearka-connect  SPEARKA's checkout to ChatGPT (status, stop, restart, logs)
        claude      Claude Code on this tree, with the rules, skills and index of the corpus
      spearka:/corpora/<path of the corpus>$

   The current directory is bound into the container.  When it is a checkout
   of one of the image's corpora, at the same path under your home as the
   corpus has under ``/corpora``, it takes the place of the baked tree and
   keeps its index; ``--tree <corpus name>`` says so for a checkout that is
   elsewhere.  Any other directory is bound at its own path: it has no index
   of its own, gets the rules that apply everywhere, and can search every
   corpus of the image.  The trees your machine's registry declares are
   bound too, at their own paths (:ref:`machine_corpora`).

   Three commands are there:

   ``spearka-chat``
      SPEARKA, as the steps above start it.  It needs a model: the inference
      host, or a hosted one named in the configuration file, in which case no
      tunnel is opened.

      .. code-block:: console

         $ cat ~/.config/spearka/local.conf
         SPEARKA_IMAGE=<registry>/spearka:<version>-<entity>
         SPEARKA_PROVIDER=anthropic
         SPEARKA_MODEL=<model name>
         ANTHROPIC_API_KEY=<key>

   ``spearka-connect``
      When the container has the SPEARKA checkout bound (``SPEARKA_SOURCE``,
      ``/opt/llm/spear`` by default), opening a shell also starts the
      ChatGPT session bridge and tunnel quietly in the background
      (:doc:`/using/supervision`); the container's own PID-1 shell stops them on exit; an additional shell does not own their lifecycle.  The command
      itself gives ``start``, ``status``, ``stop``, ``restart``, ``logs``,
      ``watch`` and ``setup``.  An unconfigured state (no tunnel id, no key)
      makes the start fail quietly and nothing is started.

   ``claude``
      Claude Code, when the image carries it.  It names no model and no key:
      it asks you to log in with your own account on the first run, and the
      login stays in your state volume.  The rules and skills that apply to
      the corpus are laid out in the container's home, never in your tree,
      and the corpus index is its ``spearka-corpus`` MCP server
      (:ref:`mcp_server`).

      It works from the knowledge base ``spearka-chat`` works from, and gets it
      the same way:

      .. list-table::
         :header-rows: 1
         :widths: 34 66

         * - What a SPEARKA request starts from
           - How Claude Code gets it
         * - the rules of the knowledge layers that apply to the corpus, the rules
             learned with ``/recall``, the corpus's map, the project's
             identity and its build and test commands
           - rule files in its ``rules/``, loaded with every session
         * - the skills whose scope covers the corpus
           - its ``skills/``, offered by their description
         * - the passages retrieved from the index for the request
           - printed by a hook on every prompt; ``search_corpus`` searches
             further
         * - the knowledge recorded for the workspace
           - printed by the same hook; ``spearka-knowledge`` lists the
             records and proposes new ones

      Its directory is ``/state/home/.claude-images/<entity>-<tier>``: each
      kind of image has its own login, settings, memory and conversations,
      which a new release of that image keeps.  It reads no ``CLAUDE.md``,
      ``.claude/`` or ``.mcp.json`` of a tree, and searches the image's index
      alone: a corpus registered or indexed on your machine reaches it once
      ``spearka --build`` made it part of an image.  Its web tools stay on; a rule
      given to every session puts the knowledge base and the tree first, the
      web coming only for what they do not cover, with its source.

      A skill added inside Claude Code stays in that directory, for that user
      alone.  One meant for others, or for ``spearka-chat`` too, is a file
      ``<name>.md`` in the state's ``skills/`` (``~/.local/state/spearka/skills``),
      which ``spearka --build TAG`` makes part of a new image, or in the
      ``client/knowledge/skills/`` of a spearka-private
      (:ref:`knowledge_layers`).

      Retrieval is not left to the model's choice in either: the hook runs
      SPEARKA's own search on each prompt.  ``/memory``, ``/skills`` and
      ``/mcp`` show, inside Claude Code, what a session was given.  A prompt
      is given at most what Claude Code reads in full, some 10 000
      characters: the knowledge, then as many passages as fit.

      **From an editor.**  ``spearka --vscode`` sets up a VS Code that stays on
      your machine (:ref:`vscode`).  To run VS Code's server in the container
      instead, its name is ``spearka-<tree>-<n>``:
      attach to it (*Dev Containers: Attach to Running Container*),
      open the tree, and install the Claude Code extension in the container.
      The extension starts its own copy of the program, which reads the same
      home and the same image-wide hook, so its panel works from the same
      base as the ``claude`` command; what the shell prepared at its start is
      the corpus of the directory it was opened in.  ``claude`` in the
      editor's terminal is the command above.

   With ``SPEARKA_CLAUDE=1`` in the build host's ``local.conf``, every base
   and project image built or published there carries Claude Code, and is
   labelled ``redistributable=false``.  An image already built gains it as one
   more layer:

   .. code-block:: console

      $ scripts/docker/add-claude.sh <registry>/spearka:<version>-<entity>

   **Your browser.**  The image carries the browser stack, and ``spearka``
   copies the SPEARKA Chrome extension to
   ``~/.local/share/spearka-chrome/extension``; it says so when you have to
   load it — once, unpacked, in ``chrome://extensions`` — or reload it after
   an update.  A session in ``--ask`` or ``--auto`` can then drive your
   Chrome: on its first browser action the launcher opens the extension's
   connect page, and you choose the tabs and click *Allow*
   (:ref:`usage`; :ref:`browser` has the details).

7. **Hand your work on** as an image.  The corpora added with ``/corpus
   add`` are in your machine's registry (:ref:`machine_corpora`); what a
   session indexes and records stays in your state directory
   (``~/.local/state/spearka``): the index ``/reindex`` builds, the knowledge
   you accepted, the skills that were saved and the rules taught with
   ``/recall``.  ``--build`` writes all of it into a new image, on top of
   everything the image you run already holds:

   .. code-block:: console

      $ spearka --build <registry>/spearka:<version>-<name>
         registry  1 added: <corpus>
         index     <collection>  (<n> chunks)
         knowledge <n> active records
         skills    1 added: <skill>
         rules     <n> learned
      built <registry>/spearka:<version>-<name>

   Both assistants then start from it: a colleague who runs the new image
   gets these additions in ``spearka-chat`` and in ``claude`` alike.  Knowledge
   an assistant only proposed stays behind until you accept it
   (``/knowledge accept <id>`` in ``spearka-chat``).

   The source trees are not copied.  A corpus whose tree is under your home
   is named by its path relative to it, so whoever runs the new image from a
   checkout at the same place under their own home, or names it with
   ``--tree``, gets its index and picks the work up.  A tree that was only
   opened, never registered, is left out: its index is tied to its path on
   your machine.

The ``--ask`` at the end is the permission mode (:ref:`usage`): confirm each
edit and command.  ``--safe`` is read-only, ``--auto`` runs without asking.
Everything a session accumulates stays in ``~/.local/state/spearka`` on your machine.

.. _machine_corpora:

The corpora of this machine
===========================

Adding a corpus is declaring a tree in the registry of your machine,
``projects.json`` of the configuration directory (``SPEARKA_CONFIG_DIR``, else
``$XDG_CONFIG_HOME/spearka``, else ``~/.config/spearka``):

.. code-block:: console

   $ spearka-chat corpus add my-driver ~/work/my-driver

At every start ``spearka`` binds each tree of that registry that exists on this
machine into the container **at its own path**, read-write like the current
directory, so the paths of the registry hold inside as they do outside.  A
relative path is rooted where the harness roots it on this machine:
``SPEARKA_CORPUS_ROOT``, else the SPEARKA checkout.  A tree inside another bind
is left to it, and a tree this machine does not have is passed over; the
session counts it at start among the corpora that are not mounted.  A tree
is refused, with one line saying why, when it would cover the image
(``/opt/spearka``, ``/corpora``), the state (``/state`` or the state
directory), the configuration directory, a system directory, or the whole
home.

The registry file itself is bound read-write at
``/opt/spearka/machine-registry.json`` (``SPEARKA_MACHINE_REGISTRY``).  The
container reads the image's registry first, which wins on a name, then this
one, which adds names, then the knowledge layers'.  ``/corpus add`` in the
container writes this file, so what it declares is declared on your
machine: a directory bound at its own path, the current one included, can
be added there.  A tree the container does not have, or one that exists only
in it (under ``/corpora``, for instance), cannot: declare it on the host and
start ``spearka`` again.

``SPEARKA_DOCKER_REGISTRY_MOUNTS=0`` in ``local.conf`` binds neither the trees
nor the registry.

A registry a container session kept in the state directory
(``<state>/projects.json``) is moved at the next start: the entries whose
tree this machine has and whose name the machine's registry lacks are added
to it, after a copy of it is saved beside it as ``projects.json.bak-<time>``,
and the file goes to ``<state>/migrated-from-client/``.

.. _container_run_layout:

Laying out your checkouts
=========================

Inside the container every corpus lives under ``/corpora``, at a path
**relative to your home directory** on the machine that built the image.  For
the SO3 family that is ``soo/so3``:

.. list-table::
   :header-rows: 1
   :widths: 25 45 30

   * - Corpus
     - Path under ``/corpora``
     - Comes from
   * - ``so3``
     - ``soo/so3/so3``
     - the SO3 repository
   * - ``so3-doc``
     - ``soo/so3/doc``
     - the SO3 repository
   * - ``u-boot``, ``avz``, ``qemu``, ``atf``
     - ``soo/so3/<name>``
     - fetched by the SO3 build
   * - ``lvgl-so3``, ``micropython-so3``
     - ``soo/so3/so3/usr/lib/lvgl``, ``…/usr/src/micropython``
     - vendored in SO3

So one clone is enough, wherever you keep it:

.. code-block:: console

   $ git clone https://github.com/smartobjectoriented/so3.git ~/soo/so3

and it is mounted with ``-v ~/soo:/corpora/soo``.  A tree you do not have is
not an error: the container prints which corpora it found and which it did
not, then works with what is there.

To see the list an image expects, ask it:

.. code-block:: console

   $ docker run --rm --entrypoint cat ghcr.io/spearka/spearka:<version>-public \
         /opt/spearka/client/projects.json

Running it
==========

.. code-block:: console

   $ mkdir -p ~/.local/state/spearka
   $ docker run --rm -it \
         --cap-drop ALL --security-opt no-new-privileges \
         --memory 2g --memory-swap 2g --pids-limit 256 --cpus 8 \
         --network host \
         --user "$(id -u):$(id -g)" \
         -e SPEARKA_API_BASE=http://127.0.0.1:8080/v1 \
         -e SPEARKA_STATE_DIR=/state -e HOME=/state/home \
         -e SPEARKA_DB_PATH=/state/vector-store \
         -v ~/.local/state/spearka:/state \
         -v ~/soo:/corpora/soo \
         -w /corpora/soo/so3/so3 \
         ghcr.io/spearka/spearka:<version>-public

Each line has a reason:

``--cap-drop ALL`` and ``--security-opt no-new-privileges``
   The commands the assistant runs execute directly in the container, with
   its rights: no Linux capability, and no way to gain one through a setuid
   binary (:ref:`isolation`).

``--memory`` … ``--cpus``
   One bound for the container as a whole — the harness, its index and every
   command — with no escape into swap.

``--network host`` and ``SPEARKA_API_BASE``
   The model endpoint.  With host networking ``127.0.0.1`` means your machine,
   so a server — or an SSH tunnel to one — listening locally is reachable as is.

``--user`` and the state volume
   Conversations, :term:`workspace knowledge`, the audit trail and — through
   ``SPEARKA_DB_PATH`` — the retrieval index you build are written to
   ``~/.local/state/spearka`` as you, and survive the container.  Without the volume
   they are lost when it exits.

``-v ~/soo:/corpora/soo`` and ``-w``
   Your checkouts, read-write: the assistant edits files when you ask it to.
   The working directory picks the corpus the session opens on.

Anything after the image name goes to the :term:`harness` unchanged, as it would to
``spearka-chat``, e.g. ``--auto``, ``--fresh`` or ``--temp 0.1`` (:ref:`usage`).
The launcher's own backend flags — ``--reds``, ``--local`` — do not apply: the
endpoint is ``SPEARKA_API_BASE``.

The first session: indexing
===========================

A public image carries **no retrieval index**: an index holds chunks of every
tree it was built from, and nothing says those may be redistributed.  The
first session on a corpus therefore answers without retrieval until you build
its index:

.. code-block:: text

   /reindex

It runs inside the container with the embedder the image carries, and writes
into ``/state/vector-store`` — your state volume — so it is done once per corpus,
not once per run.
On a CPU it takes a while for the larger trees; until then the assistant still
works, by searching the files with its tools instead of the index.

When something is wrong
=======================

``WARNING: 8 mounted corpora have no collection in the baked index``
   Expected with a public image, which carries no index: see
   `The first session: indexing`_.  It disappears for each corpus once you
   have run ``/reindex`` on it.

``Nothing mounted at /corpora``
   The ``-v`` line is missing or points at an empty directory.

``missing: so3 soo/so3/so3``
   The tree is not at the expected path; compare with
   `Laying out your checkouts`_.

The chat opens but every answer fails
   The endpoint is not reachable from the container: check
   ``curl $SPEARKA_API_BASE/models`` on the host.
