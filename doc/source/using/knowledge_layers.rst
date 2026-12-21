.. _knowledge_layers:

Knowledge layers
################

Everything SPEARKA uses at request time that a person writes and commits —
rules, corpus maps, skills, acceptance benches, corpus declarations and
published workspace knowledge — is **knowledge**, and it lives in one layout,
``client/knowledge/``, found in three places:

.. list-table::
   :header-rows: 1
   :widths: 12 44 44

   * - Layer
     - Where
     - Carried by
   * - harness
     - ``<spearka checkout>/client/knowledge/``, committed upstream; always
       used
     - every install; an image as its assembled ``knowledge`` directory
   * - base
     - ``<any dir>/spearka-private/client/knowledge/``
     - a base image built with ``--private``
   * - project
     - ``<project root>/spearka-private/client/knowledge/``
     - the project tree, and its project image

Generated data is not knowledge: history, learned rules, experience, the
user's own skills and knowledge store stay in the state directory
(:ref:`persistent-state`), and the machine's corpus registry,
``~/.config/spearka/projects.json``, stays in the configuration directory
because its paths are this machine's.

The layout
**********

Every layer has the same sub-directories, each with a README:

``rules.d/``
   Rules injected on every request, in file-name order (``10-``, ``20-``).
   A ``scope:`` header (``global``, ``corpus a b``, ``family x``, ``path
   /dir``) says where one applies. ``rules.d/corpora/<name>.md`` is the map
   of the corpus ``<name>``, read when it is the session's.

``skills/``
   Procedures offered to a turn whose corpus their ``scope`` admits
   (:ref:`context_selection`).

``benches/``
   Acceptance benches: a corpus names one with ``"bench": "<file>"`` in its
   registry entry.

``rag/``
   What retrieval is built from and can be committed. ``projects.json``
   declares the layer's corpora, in the registry's format; a relative
   ``path`` is resolved against the directory that *contains*
   ``spearka-private`` (``{"my-project": {"path": "."}}`` declares the project
   itself). ``knowledge.sqlite3`` is the consolidated workspace knowledge
   ``spearka-knowledge-publish`` writes (:ref:`knowledge`).

``index/``
   Generated vector indexes. Git-ignored but for its README: filled on a
   build host or in an image, never committed. An image keeps the base's
   index in ``index/base`` and the project's in ``index/project``.

Precedence
**********

**harness < base < project.** Everything adds up; a file of the same
relative name in a higher layer replaces the lower one — a rule, a corpus
map, a skill, a bench. An entry of a higher layer's ``rag/projects.json``
replaces the same-named entry of a lower one. The machine registry wins
over every layer's declarations: the layers only add corpora it does not
name.

``/rules`` in a session lists the rules in effect and the file each comes
from; the banner's ``knowledge:`` line names the layers and what each
holds.

Where each layer is read
************************

**On a workstation**, ``spearka-chat`` always reads the harness layer of its
install and the project layer: the nearest
``spearka-private/client/knowledge`` above the session's directory, else above
its corpus root. No variable selects either. A base spearka-private is not
read by a workstation session unless it lies above the session's directory,
where it is found as that session's project layer.

**In an image**, the harness layer is the image's assembled
``/opt/spearka/client/knowledge``:

- a base image carries the harness's knowledge and, with ``--private``, the
  base spearka-private's;
- a project image lays its project's knowledge over its base's;
- the launcher mounts a project tree, so its ``spearka-private/client/knowledge``
  is found above the session's directory and read on top, as on a
  workstation. Its ``rag/knowledge.sqlite3`` is merged over the image's common
  knowledge when the container starts.

Only what a baked corpus admits travels into an image: a rule or a skill
whose scope names a baked corpus, a family one declares, or everything
(``global``, ``any``); the maps of baked corpora; the benches they name.
The READMEs are the harness's.

Creating a layer
****************

.. code-block:: sh

   spearka-init                              # at a project root: spearka-private/client/knowledge
   spearka-init --base /srv/acme             # a base: /srv/acme/spearka-private/client/knowledge
   spearka-image build base --private /srv/acme
   cd ~/work/my-project && spearka-image build project

A spearka-private's settings are its ``local.conf``; ``spearka-init --base``
writes a commented one.  A base's is read by the personal
``~/.config/spearka/local.conf``:

.. code-block:: sh

   [ ! -r /srv/acme/spearka-private/local.conf ] || . /srv/acme/spearka-private/local.conf

A project's is read by its launcher and the image scripts, which tell a
project from a base by its ``image.env``.

``--private`` takes the spearka-private directory itself or the directory
holding it. A base carrying a base spearka-private's knowledge, or a file the
harness's ``client/knowledge`` holds that git does not track, is labelled
not redistributable.

Migrating from the former layout
********************************

The variables ``SPEARKA_RULES_DIR``, ``SPEARKA_SKILLS_DIR``, ``SPEARKA_BENCH_DIR``,
``SPEARKA_CONTENT_TREES`` and ``SPEARKA_PROJECT_TREES`` and the
``build-tiered.sh project --tree`` option are gone. The variables are no
longer read, in ``local.conf`` or the environment; remove them.

- What they named — a deployment's ``spearka-private/{rules.d,skills,benches}``
  beside the checkout — is a base spearka-private: ``spearka-init --base DIR
  --refresh`` moves it under ``client/knowledge/``, and ``spearka-image build
  base --private DIR`` (or ``update base --private DIR``) carries it.
- A project's former ``spear-private/{rules.d,skills,benches,projects.json,
  knowledge.sqlite3}``: ``spearka-init --refresh`` at the project root moves
  them to ``client/knowledge/{rules.d,skills,benches,rag/projects.json,
  rag/knowledge.sqlite3}``, and refuses when a file it would replace
  differs. The launcher warns while a project keeps the former layout.
- A spear-private's former ``engagement.env``: ``spearka-init --refresh``
  (``--base DIR --refresh`` for a base) appends its lines to ``local.conf``,
  less those already there, and removes it; it refuses when the two assign a
  variable differently.  Make the personal ``local.conf`` read
  ``local.conf`` instead: the command says so when it still names
  ``engagement.env``.
- A checkout's former ``client/rules.d``, ``client/skills`` and
  ``client/benches``: what was dropped there moves to ``client/knowledge/``
  the next time a script of the checkout runs.
- A content image of the former layout gets its rules, skills and benches
  moved under ``knowledge/`` when new code is laid on it
  (``spearka-image publish``); rebuild it to move its index.
