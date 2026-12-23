.. _vscode:

=============
Using VS Code
=============

VS Code stays on your machine, with your extensions and your checkout; SPEARKA
and Claude Code run in the project's container, with its knowledge: the rules
and skills, the corpus index and the project's ``spearka-private``.

.. code-block:: text

   host                                       container of the project
   ────────────────────────────────           ───────────────────────────────
   VS Code
     ├─ SPEARKA panel ──────── spearka --chat ────►  spearka-chat
     ├─ Claude Code panel ── spearka --claude ──►  claude   + rules, skills, index
     ├─ terminal "spearka-chat" ─ spearka --attach ► spearka-chat
     └─ editor ── your checkout ◄── bind ────►  the same files, at the same path

Setting it up
=============

You need Docker, VS Code 1.106 or later, and a project that has a
``spearka-private`` directory; for Claude Code, its extension too.  From the
project's tree, once per machine:

.. code-block:: console

   $ spearka-private/scripts/spearka --vscode

It starts the project's container, installs the *SPEARKA* extension the image
carries, and adds two settings to VS Code's user settings, keeping a copy of
the file beside it.  Then reload the window
(*Developer: Reload Window*).

Claude Code in the container has a login of its own.  Sign in once, from the
panel or from a ``claude (SPEARKA)`` terminal; the login stays in your state
directory and serves all your projects.

Working
=======

Open the project's folder as usual.

* **The SPEARKA panel**, in the side bar on the right (``Ctrl+Alt+S``), is
  ``spearka-chat``: see below.
* **The Claude Code panel** runs ``claude`` in the container.  Diffs,
  selections and file links work as before, since the files have the same
  paths on both sides, and past conversations of the project stay listed.
* **Terminals**: the arrow beside *New Terminal* offers ``spearka-chat``,
  ``claude (SPEARKA)`` and ``SPEARKA shell``.  ``spearka-chat`` opens with ``--ask``;
  change the profile's ``args`` for another mode (:ref:`usage`).

The SPEARKA panel
-----------------

The first message can be typed at once; the session takes up to a minute to
open, the time to check the image's index and standard.

* **What it changes** is shown as a diff, which *Open diff* opens in the
  editor.  When SPEARKA asks first, the diff comes before the change, with *Allow*
  and *Refuse*.
* **Permissions**: the button under the message chooses between *Read only*,
  *Ask* and *Automatic*, from the next turn on.  ``spearka.permissions`` in the
  settings is the one a window starts with, *Ask* unless you change it.
* **The editor**: the name of the file you have open, and the lines you
  selected, go with the question.  Click it to keep them out.  SPEARKA reads the
  file on disk: save it first.
* **VS Code itself**: ask SPEARKA to open a file, show a definition, rename a
  symbol, run a task or change a setting (:ref:`vscode_acts`).
* **Commands**: ``/`` lists them, as in the terminal.  ``/undo`` takes back the
  last turn's changes.
* **Stop** lets the model finish the reply it is writing; a second click does
  not wait.
* **Conversations**: ``+`` starts one, the clock lists them.  They are the same
  as in a terminal, and each is open in one place at a time.  VS Code
  reopens the last one used when its last turn is less than four hours old, and
  starts a new one otherwise; the terminal's is *default* in the list.

The container starts by itself with the first panel or terminal, and serves
every window of the project.  It ends when the machine stops, or with:

.. code-block:: console

   $ spearka --stop

Stop it to take a new image of the project, after ``spearka --pull``.

.. _vscode_acts:

What SPEARKA does in VS Code
============================

In the panel, SPEARKA acts in the editor and on your machine, outside the
container:

.. list-table::
   :header-rows: 1
   :widths: 60 20 20

   * - Action
     - *Ask*
     - *Automatic*
   * - Read and show: open files and selection, problems, symbols, definitions,
       references, tasks, commands; open a file, a diff, close a tab
     - done
     - done
   * - Change files: save, format, rename a symbol everywhere
     - **asked**
     - done
   * - Your machine: a shell command and its output, any VS Code command, a
       terminal, a task, a debug session, a setting
     - **asked**
     - done

*Read only* has the first line alone.  ``/undo`` does not take back what was
done through VS Code.  The actions refuse SPEARKA's own commands and settings: its
permissions are yours to choose.

In *Automatic*, SPEARKA therefore runs commands on your machine, with your
rights, without asking; such a command can reach whatever you can.  To keep it inside the container, turn off
``spearka.host`` in VS Code's user settings: the last line of the table is then
refused in every mode.

What Claude Code knows there
============================

In the container, Claude Code starts from SPEARKA's rules, skills and index
alone.  What the project's tree holds for it (``CLAUDE.md``, ``.claude/``,
``.mcp.json``) is not read, and it searches the image's index only, not those
your machine keeps.  Your machine's ``~/.claude`` is not mounted: its rules,
skills, settings and memory stay out, and only the project's conversations
are shared.  The image also turns off the skills, plugins and connectors of
your claude.ai account.  Claude Code's own general skills remain.

Outside a project
=================

A folder that is in no project with a ``spearka-private`` keeps the Claude Code
of your machine, with your own login and settings.

For the project's maintainer
============================

``spearka-private/scripts/spearka`` must be recent enough to know ``--chat``:
``spearka-init --refresh`` updates it, and you commit it.  The project's image
must carry the extension, so be built with SPEARKA 0.6.2 or later.  After a new
image, ``spearka --vscode`` installs the extension that goes with it.  An image without Claude Code gains it on each machine, as a
local layer tagged ``spearka-claude:<project>``, renewed when the image changes;
``spearka --stop`` then ``spearka --vscode`` updates Claude Code itself.

Limits
======

* Commands of both panels run in the container: it has the
  project, the registered corpora and the cross compilers, not the other
  programs or files of your machine, which SPEARKA reaches through VS Code
  (:ref:`vscode_acts`).
* The host's credentials are not passed on: neither an ``ANTHROPIC_API_KEY``
  nor a token set for the host's Claude Code reaches the container.
* The container reads your ssh agent's socket when it starts: after a new
  desktop session, ``spearka --stop`` gives it the new one.

Troubleshooting
===============

*The SPEARKA panel says that SPEARKA did not start*
   *Show the log* has the details.  ``spearka --attach spearka-chat`` in a terminal
   shows the same start.

*This conversation is open in another SPEARKA session*
   A terminal or another window has it: close it there, or open another one.

*The panel says that Claude Code could not start*
   Run ``spearka --attach`` in a terminal, in the project: it shows why the
   container does not start.  Its log is ``editor-<n>.log`` in the state
   directory.

*This container has no Claude Code*
   The layer could not be built, usually without access to ``claude.ai``:
   ``spearka --stop``, then ``spearka --vscode``.

``spearka-chat`` *does not reach the model*
   Open the VPN; the terminal opens the tunnel again when it starts.
