.. _uml_components:

=======================
Packages and components
=======================

The source packages, the dependencies between them, and the programs built
from them. A package is one directory of ``src/`` with its headers under
``src/include/``, as :ref:`directory_layout` describes; the functional
blocks are those of :ref:`architecture`.

Every dependency drawn here is derived from the ``#include`` graph, not from
the design documents. A script walked ``src/`` and ``src/include/``, skipped
the ``tests/`` directories and the ``test_*.cpp`` files, and drew an edge
A to B whenever a file of package A includes a header of package B
(``<client/B/...>``, ``<server/B/...>``, ``<tools/B/...>`` or
``<common/...>``). The program directories (``src/client/spearka-chat/``...)
are left out here and drawn in `Programs`_. The full graph has 149 edges,
124 of them between the 20 ``src/client`` packages, too many for one
diagram, so it is split below.

.. _uml_components_libraries:

Libraries
---------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/components-libraries.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/components-libraries.svg

.. rst-class:: center

*The four libraries and their dependencies*

Each component of ``src/`` is one static library, named in the stereotype
(``cmake/SpearkaBlock.cmake``): every package and every program directory
becomes an object library linked into it. Every package of every component
includes ``src/common``. Notice that ``src/server`` includes nothing from ``src/client``: the embedding
worker depends only on the shared protocol in ``common/sp_embed_protocol.h``.
In ``src/tools``, only ``docker`` includes client headers (from
``retrieval`` and ``state``).

.. _uml_components_outer:

Outer packages of the client
----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/components-outer.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/components-outer.svg

.. rst-class:: center

*The client packages nothing in the core depends on*

``eval`` and ``benchmarks`` are included by no other package, and
``bridge`` and ``supervisor`` only by each other: they sit on top of the
client, below the programs that use them. The diagram shows every edge
leaving them, and the two edges of ``tools/docker``. The other 16 client
packages form one strongly connected component: each of them reaches every
other through includes. ``retrieval`` belongs to it only through
``state/state_paths.h``, which its index builders include for the location of
the index. The next two diagrams show that core.

.. _uml_components_core:

Core groups
-----------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/components-core-groups.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/components-core-groups.svg

.. rst-class:: center

*The client core, by group of the source architecture*

The core packages are grouped by the categories of
``doc/design/diagrams.json`` (``Source_architecture``): control, data, norm,
model and evidence. Edges inside the small groups are drawn per package.
Edges between groups are aggregated: a label ``a / b`` counts the
``#include`` lines from the first group named in the edge to the second, then
back. Notice how much of the traffic goes between control and evidence:
``state`` and ``evidence`` are among the most included packages, while
``model`` and ``data`` are mostly included and include little.

.. _uml_components_control:

Control group
-------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/components-control.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/components-control.svg

.. rst-class:: center

*Package dependencies inside the control group of the core*

The six control packages of the core, with every edge between them. ``cli``
includes the five others and is included by none of them. ``task``,
``agent``, ``runtime`` and ``harness`` include one another in every
direction, and ``context`` is included by all of them but, of them, includes only
``task``.

.. _uml_components_programs:

Programs
--------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/components-programs.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/components-programs.svg

.. rst-class:: center

*The programs of bin/, the command groups of spearka-chat and their packages*

``bin/`` holds five programs, each a directory ``src/<component>/spearka-*/``
of the same name whose principal file ends with ``main()`` (``spearka_program``
in ``cmake/SpearkaBlock.cmake``); each links its component's library.
``spearka-chat`` is the client: the chat, and the command groups a first word
names (``spearka-chat corpus reindex``), whose tables end
``src/client/spearka-chat/chat.cpp``.  An edge from a group goes to the
packages that hold its commands' entry functions: ``corpus``, ``setup`` and
``claude`` are classes and functions of ``cli``, the index builders of
``corpus`` are in ``retrieval``, and each other group has its own package.
The chat itself includes every core package but ``completion``: one edge to
``cli`` stands for the 15.  An edge from
another program is a package its directory includes.
``spearka-network-watch`` needs only ``common``: it is a separate program
because it is copied alone onto the docker host, which has no SPEARKA.
``spearka-tools`` gathers the image staging (``tools/docker``) and the
documentation tools (``tools/design``) as subcommands. The in-container
commands, such as ``spearka-chat`` and ``spearka-connect``, are shell scripts of
``docker/`` that start these programs (see :ref:`container_run`). The
command ``spearka-chat`` (``/usr/local/bin`` in the image,
``client/spearka-chat.sh`` on a host) has the name of the program it starts;
``/opt/spearka/bin``, or the checkout's ``bin/``, comes last on ``PATH``, so
the command is the one that runs.

.. _uml_components_interfaces:

Interfaces between processes
----------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/components-interfaces.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/components-interfaces.svg

.. rst-class:: center

*Provided and required interfaces of the run-time processes*

The wire interfaces the run-time processes provide (lollipop) and require
(dashed arrow), labelled with the class that speaks them; all the SPEARKA
processes but the embedding server and the browser's run ``spearka-chat``.  ``spearka-chat bridge serve`` serves MCP
over HTTP on ``/mcp`` (``client/bridge/chatgpt_bridge.h``), used by ChatGPT
and by ``spearka-chat supervisor local`` through ``BridgeClient``, and runs the
chat on pipes through ``SpearkaProcess``.  The chat talks to a model through
``OpenaiClient`` or ``AnthropicClient`` (``client/models``) and embeds its
queries through ``/v1/embeddings``.  ``spearka-chat corpus mcp`` serves the
index as MCP over stdio (``client/cli/corpus_mcp.h``) and, when indexing is
offloaded, ``spearka-chat corpus reindex`` sends ``EmbedProtocol`` batches over
ssh to ``spearka-embed-server``, whose ``EmbedServer`` relays them to the
embedding ``llama-server``; ``bootstrap-runtime.sh --verify --probe`` checks
that path end to end.

The browser tools reach the user's Chrome through three processes outside
``spearka-chat``.  An ``McpProvider`` started by ``browser_provider_for()``
(``src/client/cli/tool_handlers.cpp``) speaks MCP over stdio to
``controller.py`` (``spearka-chrome/playwright/``), which lets through only the
tools and arguments its filter (``spearka-chrome/host/gateway.py``) allows and
relays them to Playwright's MCP server.  That server waits for the SPEARKA
Chrome extension on a loopback WebSocket whose path is a one-use secret; the
extension obtains it from the native messaging host ``ch.spearka.chrome``
once the user allows the connection.
