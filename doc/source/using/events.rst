.. _events:

The session as events
#####################

``spearka-chat --events`` is the same session for a program instead of a
terminal: what it would draw is written on standard output as JSON, one object
per line, and what the operator would type is read from standard input the same
way. SPEARKA's VS Code panel (:ref:`vscode`) is built on it.

.. code-block:: console

   $ spearka --chat --ask            # in a project: its container, the host's paths
   $ spearka-chat --events --ask     # in the container

Every other option of ``spearka-chat`` applies. The rules are those of any
session: the permission mode decides what is asked, and the audit and
``/undo`` see no difference.

Lines of text may come before the first event: the container's start-up
checks print some. A line that is not a JSON object with a ``type`` is such
text. What the programs a session runs print on their standard output becomes
``text`` events; standard error is not part of the protocol.

Events
******

.. list-table::
   :header-rows: 1
   :widths: 20 80

   * - ``type``
     - Fields
   * - ``session``
     - ``protocol`` (1), ``corpus``, ``root``, ``model``, ``mode``,
       ``conversation`` (null for the default one), ``editor`` (true: the
       ``editor`` request is known). ``history``, a list of
       ``role`` and ``text``, comes at the start and each time the conversation
       is another one: what was shown before it is to be cleared
   * - ``state``
     - ``state``: ``busy`` while a message is worked on, ``idle`` once the next
       one is awaited
   * - ``status``
     - what the turn is doing: ``text``, ``elapsed`` in seconds, ``tokens``
   * - ``assistant``
     - ``text``, the model's answer in Markdown; a turn may have several
   * - ``tool``, ``tool_result``
     - a call, ``name`` and ``arg``; its result when there is one to show,
       ``text``
   * - ``diff``
     - ``text``, the changed lines a tool was given
   * - ``change``
     - a file the session wrote or deleted: ``path``, ``exists``, and its text
       ``before`` and ``after``, null when there is none, for a binary file and
       for one over 1 MiB. A change made by a shell command has no event
   * - ``ask``, ``asked``
     - a question, ``id``, ``kind`` (``confirm`` or ``input``), ``prompt``, and
       the ``change`` it is about when it is the write of a file; then, always,
       ``asked`` with the same ``id``, ``answered`` being false when the turn
       was interrupted instead
   * - ``editor``, ``editor_done``
     - an action for the editor, ``id``, ``action`` and ``arguments``, only
       after an ``editor`` request; then, always, ``editor_done`` with the same
       ``id``, ``answered`` being false when the turn was interrupted: what
       still runs for it is to be stopped
   * - ``text``
     - any other line the terminal would show, without its colours
   * - ``conversations``
     - ``items``: ``name``, ``current``, ``held`` (open in another process),
       ``changed`` (seconds since 1970)
   * - ``error``
     - ``code`` and ``text``. ``conversation_held``: another process has this
       conversation, and the session ends
   * - ``end``
     - the session ended as asked

Requests
********

.. list-table::
   :header-rows: 1
   :widths: 20 80

   * - ``type``
     - Fields
   * - ``message``
     - ``text``: a question, or a ``/command`` as in the terminal. One sent
       during a turn waits for its end
   * - ``answer``
     - ``id``, and ``approved`` (true or false) or ``text``
   * - ``editor``
     - none: this program is an editor, the model gets the ``editor`` tool from
       the next turn on
   * - ``editor_result``
     - ``id``, ``status`` (``ok``, ``failed`` or ``denied``) and ``text``, what
       the model reads. This program applies the permissions: it runs outside
       the container
   * - ``interrupt``
     - stops the turn, as Ctrl+C does: the first lets the reply being written
       end, the second does not. A question that is open is refused
   * - ``mode``
     - ``mode``: ``safe``, ``ask`` or ``auto``, from the next turn on
   * - ``conversations``
     - none; the list comes as an event

Closing standard input ends the session. A turn that is running is
interrupted first, so that what it did is kept. Through ``docker exec`` this is
the only way: killing ``docker exec`` does not stop what it runs.

.. code-block:: text

   < {"type": "session", "protocol": 1, "corpus": "so3", "mode": "ask", ...}
   < {"type": "state", "state": "idle"}
   > {"type": "message", "text": "Fix add() in add.c"}
   < {"type": "state", "state": "busy"}
   < {"type": "tool", "name": "Update", "arg": "add.c"}
   < {"type": "ask", "id": 1, "kind": "confirm", "prompt": "Modify add.c ?", "change": {...}}
   > {"type": "answer", "id": 1, "approved": true}
   < {"type": "asked", "id": 1, "answered": true}
   < {"type": "change", "path": "/home/me/so3/add.c", ...}
   < {"type": "assistant", "text": "`add()` subtracted; it adds now."}
   < {"type": "state", "state": "idle"}
