.. _security_model:

==============
Security model
==============

.. figure:: /img/SPEARKA-Security.svg
   :width: 100%
   :alt: Modes, capabilities and the authorization pipeline

   Capability matrix and the authorization pipeline.

Execution modes
===============

Role filtering happens before these modes are evaluated.  Planning, Explorer
and Reviewer receive registry-derived read-only tool views, no memory-write or
checkpoint capability, and ``SAFE`` command execution.  Registry metadata is
not an authorization substitute: every selected command and path still passes
through the capability, workspace and command checks described below.

``SAFE`` — ``spearka-chat`` (no flag, or ``--safe``)
   The default.  Read-only work.  Nothing mutates, nothing reaches the
   network.  A write is refused outright; it is not proposed.

``ASK`` — ``--ask`` (aliases ``--confirm``, ``--no-bypass``)
   Mutation and network are possible, each behind an explicit confirmation.

``AUTO`` — ``--auto`` (aliases ``-y``, ``--yolo``, ``--bypass-permissions``)
   Mutation and network without confirmation.  ``--no-network`` takes the
   network away from any mode, the web tools included.

The ``spearka`` launcher passes the flags to ``spearka-chat``, and the startup
banner names the active mode plus the flags that reach the other two — that
line is the only place most users will ever read them.

Local operator boundary
=======================

The modes above govern the assistant and remote/non-interactive operator
commands. A local interactive terminal has a separate, explicitly human
shell route in ``cli/operator_input.cpp``. It requires both terminal streams
to be TTYs and no ``SPEARKA_BRIDGE_SESSION`` marker. The top-level CLI selects
it at startup; the model tool dispatcher cannot request it. The MCP bridge
launches children with pipes and a bridge marker, including sessions driven
by the local supervisor.

Local ``!cp``, ``!run`` and literal shell commands execute as the container
user, outside the agent's authorization and checkpoints. They are not added
to the model conversation. This is equivalent to using the container shell
directly, not permission to execute on the laptop. Specialised operator
tools retain their own policy. The host launcher can expose an explicitly
selected file through a read-only Docker bind (``--import-file``).
See :doc:`/using/usage` for the commands and their limitations.

.. _control_plane:

The control plane in front of the coding core
=============================================

The :term:`coding core` (:doc:`/reasoning/implementation`) never touches the host
itself: every read, write, deletion and command it asks for is a call on
:term:`SpearkaHost`, and SpearkaHost applies the same rules this page describes to all of
them, whichever tool asked.

**Workspace containment.** Paths are resolved, symbolic links included. Writes must land inside authorized roots; eligible host reads and outside working directories may be admitted read-only under host-read policy.
A link cannot carry a write outside it, and ``delete_file`` removes a link, not
what it points at.

**Source and write scope.** A request that names its target confines writes to
that target and what belongs to it: a sibling of the same family (another
board, another driver) is refused unless the request widened to the whole
family, and the coding core has no argument that lets a write past it. The
same judgement is applied to what a shell command writes — a redirection, the
destination of ``cp``, ``mv``, ``install``, ``ln`` or ``rsync``, the ``of=``
of ``dd``, the operands of ``rm``, ``touch``, ``mkdir``, ``tee``,
``truncate`` or ``sed -i``, and any path an inline interpreter program names —
with relative operands read from the directory the command runs in, a ``$VAR``
read as the value the command assigned it, ``x>>file`` read without its
spaces, and ``cp src dir/`` judged on ``dir/src`` (``task/classification/request_scope.cpp``). **A terminal command cannot make a change the file
tools would refuse.**

An explicit grant in the request ("you may modify the related modules", "you
may add a new module") widens the scope in every mode, and an explicit
prohibition ("do not change X") refuses in every mode. In AUTO, the scope
inferred from the request — the family of the named target, the project
boundary — is reported (logger ``spearka.scope``) rather than enforced.

**Project scope.** A command that searches outside the project (``find`` or
a recursive ``grep`` rooted elsewhere, ``locate``), or names a path of the
home directory outside it, is subject to host-read and task-scope policy; AUTO may report inferred scope deviations rather than enforce them:
another checkout is another project, not a source of this one's build.

**Generated and protected trees.** Build outputs (``/generated/``,
``/build/tmp/``, files that say *DO NOT MODIFY*, *DO NOT EDIT*,
*auto-generated* or ``@generated`` in a comment within their first ten lines)
and snapshot copies (``.back`` and ``.pristine`` trees, a ``.0`` tree beside
its live one, never a directory because of its name) are never written; the
refusal points at the source to change instead. The same words in prose do not
count (Linux's ``init/Kconfig`` uses *auto-generated* in a help text), nor do
they in the ``+`` lines of a patch, and a saved Kconfig configuration
(``defconfig``, ``*_defconfig``) is a source even under its *Automatically
generated file; DO NOT EDIT.* header. The rule belongs to the target, not to
the tool (``harness/safeguards/target_policy.cpp``): ``write_file``, ``patch``, ``delete_file``
and every shell write listed above ask the same question, about the path as
written and about its ``realpath``, so a link or a ``..`` does not change the
answer.

The parser is the boundary, and it has limits: a program may write what no
word of its command names, and nothing beneath the command makes those files
read-only. A build (``make``, ``cmake``, ``ninja``, ``bitbake``, a project's
``build.sh``, ``configure`` or a layer's ``updiff.sh``, a compiler, a test
runner) keeps writing its output, which is how generated files are meant to
change. The authority is the build's alone: every other stage of the command
must write nothing, and no redirection or ``tee`` may write into a generated
tree.

A launcher — ``timeout``, ``nice``, ``env``, ``nohup``, ``exec``,
``command``, ``time``, ``bash -c`` or ``sh -c`` — is judged by what it runs,
read through its options and, for a shell, through its script: a wrapped
build stays a build, and a wrapped write stays a write, refused the same.
A launcher this cannot read (an option it does not know, ``env -S``, words
after a ``-c`` script, a script the outer shell expands, a program that is
an expansion) is refused.

**Interpreters and scripts.** Python (a script, ``-c``, a here-document), a
shell script file, another interpreter and a program by path run like a
build, with the rights of the process that runs ``spearka-chat``. The policy
still judges what it can read: privilege (``sudo``, ``mount``), deletion and
renaming by name (``rm``, ``mv``, ``find -delete``), credentials, and a
command handed over where it cannot be read (``eval``, ``trap``, ``watch``,
an awk ``system()``, ``tar --to-command``). A start-state file is changed by
the checkpointed file tools rather than a shell write, but a program can
still rewrite it, as ``make`` can.

**Git metadata.** A repository's own state — a ``.git`` directory, a ``.git``
file (a worktree's or a submodule's) and the git directory it names, or any
directory holding git's ``HEAD`` beside its ``objects`` — is never edited by a
tool: the coding core's file tools, the legacy ones (``edit_file``,
``append_file`` and ``fetch_url``'s ``save_as`` included) and every shell
write are refused it (``harness/safeguards/target_policy.cpp``). A program
whose writes no parser sees — a script, ``patch`` fed on stdin, a Makefile
rule — is not stopped from changing it.

**Git commands.** Every git command runs, under the operator's consent and
nothing else: no subcommand, option, refspec, branch, environment assignment
(``GIT_EDITOR=… git rebase -i``, ``GIT_SSH_COMMAND=… git push``) or global
option (``-c``, ``-C``, ``--git-dir``, ``--work-tree``) is refused.  The
classification only decides what is asked:

.. list-table::
   :header-rows: 1
   :widths: 50 50

   * - Git command
     - Capabilities
   * - ``status``, ``log``, ``diff``, ``show``, ``blame``, ``grep``,
       ``rev-parse``…, and the listing forms of ``branch``, ``tag``,
       ``stash``, ``config``, ``remote``, ``worktree``, ``reflog``
     - ``filesystem:read``
   * - ``commit``, ``merge``, ``rebase``, ``reset``, ``cherry-pick``,
       ``revert``, ``tag``, ``branch -d``, ``stash``, ``clean``,
       ``checkout``, ``switch``, ``restore``, ``am``, ``apply``, ``config``,
       ``gc``, ``filter-branch``, ``update-ref``…
     - ``workspace:write``
   * - ``ls-remote``, ``remote show``
     - ``network``
   * - ``fetch``, ``pull``, ``clone``, ``remote update``, ``submodule
       update``
     - ``network``, ``workspace:write``
   * - ``push`` in every form (any branch, ``--force``, ``--delete``,
       ``--tags``, ``--mirror``), ``send-email``
     - ``network``, ``remote:write``
   * - a subcommand not listed, an alias included
     - ``workspace:write``, ``network``

What a git command changes in the worktree is judged like any other write,
and ``git clean`` removes only what the session created, as a deletion does.
Every command runs with ``GIT_TERMINAL_PROMPT=0``, ``GIT_EDITOR=true``,
``GIT_PAGER=cat`` and ``PAGER=cat`` unless the operator's environment or the
command sets them (``tool_runtime_command_env()`` in
``harness/execution/tool_runtime.cpp``): git never waits on a prompt, an
editor or a pager.  An interactive rebase takes its todo list from
``GIT_SEQUENCE_EDITOR`` (a ``sed`` script, for instance), else from
``GIT_EDITOR``; ``add -p`` reads a stdin that is not a terminal and stops.
When a GitLab token is configured, git asks a credential helper for the
GitLab host, which reads the token only then: it is in no argv, configuration
value or log.

A push and any other write to a remote (a ``curl`` POST included) carry
``remote:write``: confirmed in ``ASK``, granted in ``AUTO``, and taken away
with the network by ``--no-network``.  In ``SAFE``, a git command that only
needs the network or ``remote:write`` is asked of the operator once, as the
GitLab tools' writes are; any other ``remote:write`` command is refused there.

**Read-only and advisory turns.** A turn that only asks to be told something,
or is told not to change anything, keeps its reading tools and runs its
commands without workspace write: a command classified as writing is refused.

**Network.** A command classified as needing the network runs only if the
session's mode grants it (below). It then uses the network of the container
or host it runs in (:doc:`/harness/network`).

**What the model is told.** Only a ``denied`` result becomes a refusal: it
reaches the coding core as a one-line ``refused: …`` reason
(``harness/control_plane.cpp``).  A command the operator declines in ``ASK`` comes back
``cancelled`` and is read as an interrupted command; one that times out comes
back ``timeout``, its whole process group killed.  A turn that keeps
repeating a refused operation is stopped (:ref:`refusal_breaker`).

**External capabilities.** ``spearka-capability`` and ``spearka-knowledge`` are
host commands that SpearkaHost answers itself, never through a shell; a
capability runs only through the gateway's scope, schema and read/write checks,
and its MCP provider runs on the host, outside the container
(:doc:`/using/capabilities`, :doc:`/using/knowledge`).

**Audit and evidence.** Every call is audited, every mutation checkpointed for
``/undo``, and every call recorded as canonical evidence — what it changed,
what it ran, how that ended — from which the turn's verdict is computed
(:doc:`/reasoning/evidence`).

Capabilities
============

.. code-block:: c

   /* harness/tool_primitives.cpp: the values of enum tool_primitives_capability */
   static const char *const capability_values[] = {
       "filesystem:read",
       "host:read",
       "workspace:write",
       "shell:complex",
       "network",
       "gpu",
       "ssh",
       "remote:write",
       "gitlab:merge",
       "github:merge",
       "browser",
       "container-runtime",
       "secrets",
   };

The default policy:

.. list-table::
   :header-rows: 1
   :widths: 40 20 20 20

   * - Capability
     - SAFE
     - ASK
     - AUTO
   * - ``filesystem:read``
     - yes
     - yes
     - yes
   * - ``host:read``
     - yes
     - **confirmed**
     - yes
   * - ``workspace:write``
     - no
     - yes
     - yes
   * - ``shell:complex``
     - **yes**
     - yes
     - yes
   * - ``network``
     - no
     - **confirmed**
     - **yes**
   * - ``remote:write``
     - no (git: **confirmed**)
     - **confirmed**
     - **yes**
   * - ``gitlab:merge``, ``github:merge``
     - no
     - **confirmed**
     - **yes**
   * - ``browser``
     - no
     - changes **confirmed**
     - **yes**

The GitLab API tools (``gitlab_api``, ``gitlab_graphql``) reach every
endpoint the operator's token can, with no list of their own.  A read follows
the web policy; a write (POST, PUT, PATCH, DELETE, or a GraphQL mutation) is
granted in ``AUTO`` like ``remote:write`` and, like a git push, asked of the
operator once per call in ``SAFE`` as in ``ASK``.  Every
call is audited without its token (``client/GITLAB.md``).

``gitlab:merge`` and ``github:merge`` gate the ``gitlab_mr_merge`` and
``github_mr_merge`` tools, which merge one green, mergeable request of the
configured project only after re-reading its head.  ``browser`` gates
``browser_list`` and ``browser_call``, which drive the user's Chrome
(:ref:`browser`); a browser call that only reads is not confirmed.

Why reading outside the workspace is a grant, not a hole
--------------------------------------------------------

``host:read`` lets a read-only command name an absolute path that no declared
root contains.  Refusing them would make whole questions unanswerable — "read
the notes in ``/srv/notes``" — while buying no containment, because looking at
a file is not changing it.

The grant covers reading: a command that writes outside the declared trees
is classified as such and judged by the write rules.  What the files are
physically, read-only or not, is Docker's business: the mounts the launcher
gives the container.

Two things stay refused, and each is checked against both the literal
spelling and the resolved one, so a symlink is not a way round:

* **credential stores** — ``.ssh``, ``.gnupg``, ``.aws``, ``.docker``,
  ``.kube``, ``.netrc``, ``.pgpass``, ``.git-credentials``, ``id_*``,
  ``shadow``, ``gshadow``, ``sudoers``.  The model is served over the network: a file read here is a
  file sent there.
* **relative ``..`` traversal** — the classifier cannot know which directory a
  shell stage resolved against, so the same string may denote two files.  The
  refusal says to name the path absolutely instead.

``host:read`` is listed as sensitive, so ``ASK`` confirms each command that
leaves the declared trees, and every such read is recorded in the audit trail
even though it is read-only.

Why SAFE may run a pipeline
---------------------------

``SAFE`` grants ``shell:complex`` because refusing ``find … | head`` while
allowing ``find … -type f`` would buy nothing, and an assistant that cannot
pipe cannot search a tree.

Writing is refused by the classification: a redirection or a writing binary
declares ``workspace:write``, which ``SAFE`` does not grant.  No read-only
mount stands behind it any more, so a program that writes on its own is not
stopped by SPEARKA; a read-only Docker mount is the physical bound when one is
wanted.  ``tee`` is listed among the mutating
binaries for exactly that reason — it writes a file with no redirection
operator, so the ``>`` heuristic never sees it — while a redirection to
``/dev/null`` demands no write access, since it writes nothing.

Why AUTO has the network, and how to take it away
-------------------------------------------------

``AUTO`` is ``ASK`` without the prompt, so it cannot grant *less* than
``ASK``: network access, whose consequences leave the machine and cannot be
reviewed afterwards from the workspace diff, is confirmed in ``ASK`` and
granted in ``AUTO``.

``--no-network`` is the way to an offline session, and it means the whole
session: ``CapabilityPolicy::without_network()`` drops it from every mode,
with ``remote:write``, the two merges and ``browser``, and the chat (``spearka-chat/chat.cpp``) also withholds ``search_internet`` and ``fetch_url``.
Those two reach the internet from the chat process, outside the capability
policy entirely, so a flag that only emptied the execution modes would have
read as offline without being it.

Reading a page needs no capability at all: ``fetch_url`` is a native tool, so
it works in ``SAFE``.  Its boundary is written in ``harness/web/web_fetch.cpp`` instead —
http/https only, public addresses re-checked at every redirect, a byte cap
enforced while streaming.  Saving one to disk is a mutation and goes through
the ordinary write authorization, so ``SAFE`` refuses it.

Declared but not implemented
----------------------------

``gpu``, ``ssh``, ``container-runtime`` and ``secrets`` are named in the enum
but no mode grants them, so a command classified as needing one is refused
by the authorization like any other missing capability.

Command classification
======================

``CommandPolicy::classify()`` maps a command to one of the classes below
(``CommandPolicy::classify_script()`` judges a coding-core ``terminal`` command, which always
runs as a bash script, as that script); ``CommandPolicy::authorize()`` then
checks the class and its required capabilities against the mode:

``READ_ONLY``
   Inspection only.  Available in every mode.

``WORKSPACE_MUTATING``
   Writes inside the workspace.  Needs ``workspace:write``.

``SHELL_COMPLEX``
   Needs shell syntax — pipes, redirections, substitutions.  Needs
   ``shell:complex``, and is executed as an explicit ``bash -lc <script>``
   argv (``/bin/sh`` where there is no bash), behind a
   ``set -o pipefail`` prelude so a failed stage is not masked by the last
   one.  The :term:`harness` never uses ``shell=True``.

``DANGEROUS``
   Refused.

Two rules about redirections are worth stating, because getting them wrong is
expensive in both directions:

* ``<`` and ``>`` introduce a **file**, not a command.  Read as a command
  stage, ``/dev/null`` would trip the "argv[0] contains a slash" rule and
  refuse ``ls 2>/dev/null`` — the most common idiom in shell — as a
  *dangerous shell stage*; an assistant that cannot suppress stderr cannot
  search a tree.
* The redirection **target is still checked, as a path**.  An absolute target,
  or one escaping the workspace, stays dangerous; ``/dev/null``,
  ``/dev/stdout`` and ``/dev/stderr`` are the documented exceptions, since they
  discard rather than write.

The workspace boundary
======================

``Workspace::resolve()`` is the single gate for every filesystem tool path.

Roots
-----

The boundary is a **set of roots**, not a single directory.

*Primary root* — the launch directory.  Relative paths resolve there and
nowhere else, so one string never denotes two files depending on the root list.

*Extra roots* — the corpora registered in ``projects.json``, and the build
tree that encloses the launch directory when there is one (recognised by its
``env.sh`` and ``scripts/build.sh``).  They are declared so a file in another
tree can be edited, or a component built from its umbrella, without
relaunching; ``--single-root`` drops them and restores the
launch-directory-only boundary.  Because widening
the write boundary must never be silent, the startup banner names the count.

A root is addressed by its own path, by the commands and the file tools
alike: there is one addressing scheme.  Every root has the same access as
the primary (read only in ``SAFE``, read-write otherwise).  Roots are
canonicalised, deduplicated, and never nested — a nested root would make a
path's label ambiguous.  A registry entry whose tree has disappeared is
dropped rather than fatal.  A path into the launch directory may be given
relative or absolute.

``/tmp`` is the real ``/tmp`` of the container or host, for the file tools
and the commands alike.  Each session also has a private scratch directory
(under ``$SPEARKA_SCRATCH_ROOT``, else ``spearka/scratch`` in
``$XDG_CACHE_HOME`` or ``~/.cache``), its commands' ``TMPDIR``, removed when
the session ends.  The file tools accept a path under ``/tmp`` or in that
scratch and label it by its own path.

Audit labels qualify a secondary root — ``so3:usr/src/ping.c`` rather than a
bare relative path that would read like a file of the launch directory.

The command classifier follows the same rule: an argument or redirection
target under a root is not an escape, while ``/etc/passwd`` and anything
traversing out of a root stay dangerous.

.. code-block:: c++

   resolved = sp_path_resolve(anchored(this, candidate), false);
   containing = this->containing_root(resolved);   /* NULL if under no root */

*Symlink escape.*
   ``sp_path_resolve()`` follows every existing symlink component, **including
   the parent of a file that does not yet exist**.  Checking containment on
   the resolved path is what stops a write to ``workspace/link-to-etc/passwd``
   — from every root, not only the primary one.

Audit
=====

``AuditLogger::record_mutation()`` (``harness/execution/tool_runtime.cpp``) appends a metadata-only record for mutating
attempts.  What is deliberately **not** recorded: file contents, command
output, environment values.

Two redactions happen before anything is written:

.. code-block:: text

   (?i)\b(api[_-]?key|token|password|secret)\s*=\s*[^\s]+

and leading ``KEY=value`` environment assignments are stripped from the argv
before the executable summary is derived, so ``FOO=secret make`` is summarised
as ``make``, not as something containing ``secret``.

.. _isolation:

Isolation and privileges are Docker's
=====================================

SPEARKA runs an authorized command directly, as a child process in a process
group of its own: its working directory is the session workspace, its
environment the session's (``PATH`` with the toolchains, ``SSH_AUTH_SOCK``
for git over ssh, ``HOME``), its ``TMPDIR`` the session's scratch.  A timeout
or a cancelled turn kills the whole group.  SPEARKA confines nothing beneath
the command: what the command may touch, and with which privileges, is what
the process running ``spearka-chat`` may.

In the container, that is what the launcher (``scripts/docker/spearka``) gives
it:

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - ``docker run`` option
     - Effect
   * - ``--cap-drop ALL``
     - no Linux capability, even for a process that becomes root
   * - ``--security-opt no-new-privileges``
     - no privilege gained through a setuid or file-capability binary
   * - ``--user <uid>:<gid>``
     - commands run as the user, whose files keep their ownership
   * - ``--memory`` = ``--memory-swap``
     - one memory bound for the whole container, with no escape into swap
   * - ``--pids-limit``
     - a bound on the number of processes
   * - ``--cpus``
     - optional CPU bound
   * - ``--network``
     - ``host`` by default: the localhost tunnel to the inference host
   * - ``--read-only``
     - the image's own files cannot be changed; ``/tmp`` and ``/var/tmp``
       are tmpfs mounts, executable so a build can run what it compiles
   * - mounts
     - read-write: the current directory or project tree, the state
       volume, the trees of the machine's registry at their own paths and
       that registry file alone (never its directory, which holds keys).
       Read-only: the toolchains, the files named with ``--import-file``.
       A registry tree that would cover the image, the state, the
       configuration directory, a system directory or the whole home is not
       bound (:ref:`machine_corpora`)

The defaults are tightened or loosened in the ``local.conf`` of
``spearka-private`` (:doc:`/using/configuration`):

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Variable
     - Meaning
   * - ``SPEARKA_DOCKER_NETWORK``
     - ``--network`` value; default ``host``.  ``none`` cuts commands off
       the network, at the cost of the inference tunnel
   * - ``SPEARKA_DOCKER_MEMORY``
     - memory bound of the container, swap included; default three
       quarters of the machine's memory
   * - ``SPEARKA_DOCKER_PIDS``
     - ``--pids-limit``; default 4096
   * - ``SPEARKA_DOCKER_CPUS``
     - ``--cpus``; unset by default
   * - ``SPEARKA_DOCKER_READ_ONLY``
     - ``0`` drops ``--read-only`` and its tmpfs mounts; default ``1``
   * - ``SPEARKA_DOCKER_REGISTRY_MOUNTS``
     - ``0`` binds neither the trees of the machine's registry nor the
       registry itself; default ``1``
   * - ``SPEARKA_DOCKER_ARGS``
     - further ``docker run`` arguments, split on blanks: ``--ulimit
       nofile=4096``, a read-only bind…

.. admonition:: A host run has no isolation
   :class: warning

   ``spearka-chat`` started outside a container runs every authorized command
   with the user's own rights, on the user's own files and network.  The
   startup banner says so: ``commands   run directly (no container)``.  The
   execution modes and the command classification still decide what runs;
   nothing stops what runs.

Current host-read and credential boundary
=========================================

The current AUTO path distinguishes task-focus guidance from hard permission
gates. Eligible outside reads and existing outside terminal working
directories may be admitted; they do not enlarge the writable workspace.
Credential stores are denied to the file tools and to the commands that name
them. Protected targets,
destructive command classification and read-only intent remain separate
checks. Native Web reads use the controller path, not the terminal network
capability; see :doc:`/using/web_research`.
