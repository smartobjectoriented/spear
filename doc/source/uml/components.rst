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
``<common/...>``). The program directories (``src/client/spear-chat/``...)
are left out here and drawn in `Programs`_. The full graph has 147 edges,
122 of them between the 20 ``src/client`` packages, too many for one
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
(``cmake/SpearBlock.cmake``): every package, and every program directory
but its ``main.cpp``, becomes an object library linked into it. Every package of every component includes ``src/common``. Notice
that ``src/server`` includes nothing from ``src/client``: the embedding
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
client, below the programs that use them. The diagram shows every edge leaving them, and
the two edges of ``tools/docker``. Notice that ``retrieval`` includes only
``common``, so it is a leaf any package can use. The other 15 client
packages form one strongly connected component: each of them reaches every
other through includes. The next two diagrams show that core.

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

*The programs of bin/ and the packages their directories use*

Each program of ``bin/`` is a directory ``src/<component>/spear-*/`` of the
same name: ``main.cpp`` holds its ``main()`` and the other files are what
only this program runs (``spear_program`` in ``cmake/SpearBlock.cmake``); it
links its component's library. An edge is a package whose header a file of
the program's directory includes, so it shows what each program builds on.
``spear-chat`` includes ``cli``, every other core package but
``completion``, and ``retrieval``: one edge stands for the 15.
``spear-network-watch`` needs only ``common``.
``spear-tools`` gathers the image staging (``tools/docker``) and the
documentation tools (``tools/design``) as subcommands. The in-container
commands, such as ``spear-chat`` and ``spear-connect``, are shell scripts of
``docker/`` that start these programs (see :ref:`container_run`). The
command ``spear-chat`` (``/usr/local/bin`` in the image,
``client/spear-chat.sh`` on a host) has the name of the program it starts;
``/opt/spear/bin``, or the checkout's ``bin/``, comes last on ``PATH``, so
the command is the one that runs.

.. _uml_components_interfaces:

Interfaces between programs
---------------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/components-interfaces.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/components-interfaces.svg

.. rst-class:: center

*Provided and required interfaces of the run-time programs*

The wire interfaces the run-time programs provide (lollipop) and require
(dashed arrow), labelled with the class that speaks them. ``spear-bridge``
serves MCP over HTTP on ``/mcp`` (``client/bridge/chatgpt_bridge.h``), used
by ChatGPT and by ``spear-supervisor`` through ``BridgeClient``, and runs
``spear-chat`` on pipes through ``SpearProcess``. ``spear-chat``
talks to a model through ``OpenaiClient`` or ``AnthropicClient``
(``client/models``) and embeds its queries through ``/v1/embeddings``.
``spear-corpus`` serves the index as MCP over stdio
(``client/cli/corpus_mcp.h``) and, when indexing is offloaded, sends
``EmbedProtocol`` batches over ssh to ``spear-embed-server``, whose
``EmbedServer`` relays them to the embedding ``llama-server``;
``spear-embed-probe`` checks that path end to end.
