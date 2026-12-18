.. _vscode:

=============
Using VS Code
=============

VS Code stays on your machine, with your extensions and your checkout; SPEAR
and Claude Code run in the project's container, with its knowledge: the rules
and skills, the corpus index and the project's ``spear-private``.

.. code-block:: text

   host                                       container of the project
   ────────────────────────────────           ───────────────────────────────
   VS Code
     ├─ Claude Code panel ── spear --claude ──►  claude   + rules, skills, index
     ├─ terminal "spear-chat" ─ spear --attach ► spear-chat
     └─ editor ── your checkout ◄── bind ────►  the same files, at the same path

Setting it up
=============

You need Docker, VS Code with its *Claude Code* extension, and a project that
has a ``spear-private`` directory.  From the project's tree, once per machine:

.. code-block:: console

   $ spear-private/scripts/spear --vscode

It adds two settings to VS Code's user settings, keeping a copy of the file
beside it, and starts the project's container.  Then reload the window
(*Developer: Reload Window*).

Claude Code in the container has a login of its own.  Sign in once, from the
panel or from a ``claude (SPEAR)`` terminal; the login stays in your state
directory and serves all your projects.

Working
=======

Open the project's folder as usual.

* **The Claude Code panel** runs ``claude`` in the container.  Diffs,
  selections and file links work as before, since the files have the same
  paths on both sides, and past conversations of the project stay listed.
* **Terminals**: the arrow beside *New Terminal* offers ``spear-chat``,
  ``claude (SPEAR)`` and ``SPEAR shell``.  ``spear-chat`` opens with ``--ask``;
  change the profile's ``args`` for another mode (:ref:`usage`).

The container starts by itself with the first panel or terminal, and serves
every window of the project.  It ends when the machine stops, or with:

.. code-block:: console

   $ spear --stop

Stop it to take a new image of the project, after ``spear --pull``.

What Claude Code knows there
============================

In the container, Claude Code starts from SPEAR's rules, skills and index, and
from what the project's tree itself holds for it (``CLAUDE.md``, ``.claude/``,
``.mcp.json``).  Your machine's ``~/.claude`` is not mounted: its rules,
skills, settings and memory stay out, and only the project's conversations
are shared.  The image also turns off the skills, plugins and connectors of
your claude.ai account.  Claude Code's own general skills remain.

Outside a project
=================

A folder that is in no project with a ``spear-private`` keeps the Claude Code
of your machine, with your own login and settings.

For the project's maintainer
============================

``spear-private/scripts/spear`` must be recent enough to know ``--vscode``:
``spear-init --refresh`` updates it, and you commit it.  Nothing else is needed
from the project.  An image without Claude Code gains it on each machine, as a
local layer tagged ``spear-claude:<project>``, renewed when the image changes;
``spear --stop`` then ``spear --vscode`` updates Claude Code itself.

Limits
======

* Commands of the panel's Claude Code run in the container: it has the
  project, the registered corpora and the cross compilers, not the other
  programs or files of your machine.
* The host's credentials are not passed on: neither an ``ANTHROPIC_API_KEY``
  nor a token set for the host's Claude Code reaches the container.
* The container reads your ssh agent's socket when it starts: after a new
  desktop session, ``spear --stop`` gives it the new one.

Troubleshooting
===============

*The panel says that Claude Code could not start*
   Run ``spear --attach`` in a terminal, in the project: it shows why the
   container does not start.  Its log is ``editor-<n>.log`` in the state
   directory.

*This container has no Claude Code*
   The layer could not be built, usually without access to ``claude.ai``:
   ``spear --stop``, then ``spear --vscode``.

``spear-chat`` *does not reach the model*
   Open the VPN; the terminal opens the tunnel again when it starts.
