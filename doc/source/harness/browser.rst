.. _browser:

========================
SPEARKA Chrome (Browser)
========================

SPEARKA drives the user's own Chrome: the profile, the sign-ins and the tabs the
user already has.  It opens pages, reads them, clicks and types, and reaches
what Chrome keeps outside pages — history, tabs, bookmarks, downloads, site
permissions and privacy settings.  The user approves it in Chrome and watches
every action happen there.

Nothing is installed on the host but the SPEARKA Chrome extension: Node, the
Playwright MCP server and the controller all live in the SPEARKA image.

Architecture
============

.. code-block:: text

   host                                      container (spearka launcher)
   ─────────────────────────────────────     ──────────────────────────────────────
   Chrome + SPEARKA Chrome extension  ◄─ws──── playwright-core "mcp" (Node)  127.0.0.1
        │  native messaging                       ▲ stdio
        ▼                                         │
   ch.spearka.chrome pairing host ──docker exec──► controller.py + filter.py
   (temporary, launcher-owned)                    ▲ stdio (MCP)
                                                  │
                                             spearka-chat: browser_list / browser_call

**SPEARKA Chrome** is Microsoft Playwright's Chrome extension (Apache-2.0),
built with SPEARKA's identity (extension ID ``iphfnodckehefkbbogbehalibopiehml``)
and SPEARKA's changes: the pairing flow, the approval kept for the Chrome
session, the green frame, and the ``SPEARKA.*`` commands that reach Chrome's own
APIs (``chrome.history``, ``chrome.tabs``, ``chrome.bookmarks``, …), since
Chrome forbids the debugger on ``chrome://`` pages.

**The Playwright MCP server** is ``playwright-core``'s own ``mcp`` command,
built from the same pinned source as the extension.  It listens on
``127.0.0.1`` of the container — which uses the host's network — for the
extension's one connection, and adds SPEARKA's tools, its visible cursor and a
20-second limit per action.

**The controller** (``/run/spearka-browser/controller.py``) is the only way the
chat reaches that server: ``spearka-chat`` starts it on the first browser call,
over stdio, and it starts Node in turn.  It serves MCP through
``filter.py`` — ``spearka-chrome/host/gateway.py`` in the image — which admits
only allowlisted tools and arguments and rebuilds each tool's schema from its
own allowlist.

**The pairing host** (``ch.spearka.chrome``) is a native messaging helper the
``spearka`` launcher registers for the life of the session.  It routes a
pairing request from the extension to the container that made it, and gives
the extension the relay address only when the user approves.

Where it comes from
-------------------

``src/client/browser/playwright/`` is the upstream Playwright tree, pinned by
``spearka-chrome/playwright/vendor.sh`` (Playwright 1.66.0, revision
``3c14ce782706e0a5c474a7034e5eafbd4fe0b7a4``) and trimmed of its test suites,
examples and browser patches.  It is upstream code: SPEARKA's changes are not
made there.  The ``browser-build`` stage of ``docker/Dockerfile.harness``
applies ``spearka-chrome/playwright/prepare_embedded.py`` and the files of
``spearka-chrome/playwright/overlay/`` to a copy, builds ``playwright-core`` and
the extension with ``npm ci``, and the ``code`` stage lays the result, with
Node, under ``/run/spearka-browser`` in every image.  Nothing is downloaded at
run time.

Installing the extension
========================

The ``spearka`` launcher copies the extension and the pairing host out of the
image into ``~/.local/share/spearka-chrome`` (``$XDG_DATA_HOME/spearka-chrome``)
whenever the image changes, never from a tree the container can write.  The
first time, it says so:

.. code-block:: text

   spearka: load SPEARKA Chrome once, unpacked, from ~/.local/share/spearka-chrome/extension (chrome://extensions)

In Chrome, open ``chrome://extensions``, turn on *Developer mode*, choose
*Load unpacked* and select that directory.  Chrome does not reload an unpacked
extension by itself: when a new image changes it, the launcher says
``SPEARKA Chrome changed: reload it in chrome://extensions``, and the extension's
reload button applies it.

On GNOME under Wayland the launcher offers once to install the *Window Calls*
GNOME Shell extension, which GNOME confirms; without it, Chrome cannot be
brought in front of other windows there.

Only the ``spearka`` launcher prepares the extension and pairing; it does so on
a host with a display (``DISPLAY`` or ``WAYLAND_DISPLAY``) and
``/usr/bin/python3``.

Pairing and approval
====================

#. When a session first needs the browser, the Playwright server listens on
   ``127.0.0.1`` at an address that ends in a 256-bit random path, and writes
   it to a private directory of the controller.  The address works once.
#. The launcher's watcher sees the pending request (``docker exec`` into its
   own container) and opens SPEARKA Chrome's *Connect to SPEARKA* page with only a
   public request identifier in the URL.  When Chrome is not running, it
   starts the user's Chrome, default profile, on that page.
#. The page comes to the front and lists the tabs.  The user selects the tabs
   SPEARKA may control and presses *Allow*.  Only then does the extension ask
   the pairing host for the address, which the host reads from the container
   through ``docker exec``; it connects, and SPEARKA's call goes on.

The approval lasts the Chrome session: later SPEARKA sessions, of this launch or
the next, reconnect at once to the tabs given last (or a blank tab), until
Chrome closes.  The pairing waits up to five minutes for the approval; past
that, the call fails with *SPEARKA Chrome pairing timed out; approve a new
request.*

The address never reaches the model, Chrome's command line or URL, the logs
or the bridge's recorded console.

Manual pairing
--------------

When automatic pairing is unavailable — no display, Chrome not reachable,
the launcher says ``automatic Chrome pairing unavailable; manual pairing
retained`` — an interactive ``spearka-chat`` shows the one-use address on its
controlling terminal after 12 seconds.  A bridge or piped session never prints
it; read it from a separate trusted terminal instead:

.. code-block:: console

   $ docker exec -it <spearka-container> python3 -I /run/spearka-browser/show_pairing.py

In Chrome, open SPEARKA Chrome's *Connect to SPEARKA* page, paste the address,
*Select tabs*, then *Allow*.  Never paste the address into the chat, and do
not record the terminal while it is shown.

What the user sees
==================

* Chrome comes to the front, with the tab SPEARKA works in active.
* Each tab SPEARKA controls is framed in green while it does.
* Before SPEARKA clicks, types, selects, checks, hovers or drags, a green
  cursor labelled *SPEARKA* glides to the element and SPEARKA waits two seconds,
  so each step can be followed.  The cursor fades out once SPEARKA stops.
  ``SPEARKA_BROWSER_STEP_MS``, set where ``spearka`` is launched, changes the
  pause in milliseconds; ``0`` turns the cursor off.
* Chrome shows its own banner that an extension is debugging the browser.
* At the end of each turn, SPEARKA lets go: the frame and the banner go away,
  and the next turn reconnects without asking.

The chat prints no line for browser calls — the user follows them in
Chrome — but the audit log and the session record keep every one.

Tools
=====

The model sees two tools, ``browser_list`` and ``browser_call``.
``browser_list`` returns the tools the controller admits, with their schemas;
``browser_call`` runs one of them by name, its arguments checked against that
listing.

.. list-table::
   :header-rows: 1
   :widths: 32 68

   * - Tool
     - What it does
   * - ``browser_navigate``, ``browser_navigate_back``
     - open an ``http`` or ``https`` URL; go back
   * - ``browser_snapshot``
     - read the page as an accessibility snapshot whose ``ref`` strings
       name the elements
   * - ``browser_scroll_to``
     - scroll the page, or the panel holding an element, until it is in view
   * - ``browser_click``, ``browser_hover``, ``browser_drag``,
       ``browser_type``, ``browser_press_key``, ``browser_select_option``
     - act on an element given by its ``ref``
   * - ``browser_mouse_move_xy``, ``browser_mouse_click_xy``,
       ``browser_mouse_drag_xy``, ``browser_mouse_wheel``
     - act at page coordinates
   * - ``browser_wait_for``
     - wait 0 to 30 seconds
   * - ``browser_history``
     - search the history, and open ``chrome://history`` for the user
   * - ``browser_chrome_tabs``
     - every tab and window: list, open, close, activate, group
   * - ``browser_bookmarks``
     - list, search, create, remove
   * - ``browser_downloads``
     - the latest downloads
   * - ``browser_site_settings``
     - get or set one site's permission (camera, microphone, notifications,
       popups, javascript, location, images, cookies, automaticDownloads)
   * - ``browser_privacy``
     - list, get or set Chrome's privacy settings open to extensions
   * - ``browser_clear_data``
     - delete browsing data, optionally of the last minutes only

Nothing else passes the filter: no script evaluation, no file upload or
download, no cookies or storage, no ``browser_tabs``, and no argument naming a
file.  Text typed is bounded, and ``browser_navigate`` refuses a URL with
credentials or another scheme.

Limits
======

* **Modes.**  The ``browser`` capability is granted in ``ASK`` and ``AUTO``,
  never in ``SAFE``, and ``--no-network`` takes it away
  (:doc:`/harness/security_model`).  The image's embedded browser must also be
  intact: the controller, the filter, Node and the server regular files
  owned by root and writable by no one else, so that a container cannot pair
  the user's Chrome with code of its own.
* **Confirmation.**  In ``ASK``, every call that changes something is
  confirmed (*Run browser tool …?*).  Reads are not: ``browser_snapshot``,
  ``browser_scroll_to``, ``browser_history``, ``browser_downloads``, and the ``list``, ``search`` or
  ``get`` actions of the browser-wide tools.  A turn that asks to change
  nothing refuses the others, except ``browser_navigate`` and
  ``browser_navigate_back``: a question may open a page.
* **Role.**  Only the main role may call the browser.
* **Time.**  Each action has 20 seconds, the cursor's pause included.  A click
  on an element that an open dialog covers fails at once and names the
  dialog.
* **Error pages.**  When an action lands on an HTTP error (4xx or 5xx), the
  answer tells the model to go back rather than leave the user on it.
* **Pages.**  ``chrome://`` pages cannot be navigated or read; the
  browser-wide tools reach what they show.

Security boundary
=================

* The extension and the pairing host come from the image, are copied
  outside every tree the container can write, and are refused when
  ``~/.local/share/spearka-chrome`` lies inside a mounted tree: the model cannot
  change what Chrome loads.
* The pairing host's manifest allows only SPEARKA Chrome's origin.  The
  launcher runs a private snapshot of it from
  ``/run/user/<uid>/spearka-chrome-native``, registers
  it in ``~/.config/google-chrome/NativeMessagingHosts`` (and Chromium's,
  when present) and removes it after the last launcher exits.
* The relay accepts one WebSocket connection, from SPEARKA Chrome's origin, on
  its secret path.
* Commands run as the same user in the same container as the controller,
  and nothing separates them from ``/run/spearka-browser`` or the loopback
  relay (:doc:`/harness/network`): the boundary is the one connection the
  relay accepts and the pairing approved in Chrome.
* Page content is untrusted data: the model is told so, and
  ``browser_list``'s output is marked as such.
* The boundary does not defend against a privileged host process or the
  user's own Docker-capable account, which can inspect the container.

Troubleshooting
===============

``ERROR browser_call: browser not granted or relay unavailable``
   The session is ``SAFE`` or offline, or the image's browser is missing or
   altered.

``spearka: automatic Chrome pairing unavailable; manual pairing retained``
   No registration was possible: pair by hand (`Manual pairing`_).

``spearka: … is inside a mounted tree …; SPEARKA Chrome is not updated or paired``
   Move ``~/.local/share/spearka-chrome`` out of the trees the container mounts.

*SPEARKA Chrome pairing timed out*
   Nobody approved within five minutes: approve the next request.

*SPEARKA connection failed. Try the manual pairing address.* on the connect page
   Automatic pairing failed for this request: pair by hand
   (`Manual pairing`_).

``ERROR browser_call: tool not admitted by host``
   The name is not in ``browser_list``'s output.

Chrome stays behind other windows on GNOME Wayland
   Install the *Window Calls* GNOME Shell extension.

The offline checks of the controller's filter and the pairing host run
without Chrome or Docker:

.. code-block:: console

   $ cd spearka-chrome && python3 -m unittest discover -s tests -t .
