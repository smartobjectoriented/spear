.. _uml_deployment:

===============
Deployment view
===============

Where the parts of SPEARKA run, and the images they run from. The procedures
behind these diagrams are in :ref:`container`, :ref:`container_run` and
:ref:`inference_host`.

.. _uml_deployment_nodes:

Nodes and connections
---------------------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/deployment-nodes.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/deployment-nodes.svg

.. rst-class:: center

*SPEARKA deployed: workstation, container, inference host, registries*

The operator runs the launcher ``scripts/docker/spearka`` (``spearka`` on the
PATH) from a host terminal in the tree to work on. It runs the container with
``--network host``, binds the state directory (``~/.local/state/spearka`` by default) at ``/state`` and the tree
under ``/corpora``, and keeps the image's index in a named volume
``spearka-index-*`` so that it is not copied at every start. Inside,
``spearka-chat`` goes through ``docker/entrypoint.sh``, which starts a CPU
``llama-server`` for query embeddings (``docker/embed-endpoint.sh``, which
runs ``server/scripts/serve-embed.sh``) before it execs the program ``spearka-chat``.
Notice that the chat model is never in the container: ``SPEARKA_API_BASE``
points at the launcher's ssh ControlMaster tunnel (local port 8082 by
default), which ``spearka-network-watch`` checks and re-opens, towards the
``llama-server`` that ``server/inference/serve.sh`` runs on the inference
host. Corpus indexing can be offloaded too: ``spearka-chat corpus`` sends batches
over ssh in the ``EmbedProtocol`` format to ``spearka-embed-server``
(``embed/run-worker.sh``), which relays them to the host's own embedding
endpoint. ``spearka-connect`` starts ``spearka-chat bridge serve`` and the OpenAI
``tunnel-client`` that lets ChatGPT drive a session. Images are pulled from
the ``reds-gitlab.heig-vd.ch:5050`` registry that ``scripts/docker/push.sh``
sends private bases and projects to (the launcher's default is the release's
base image there, when the checkout names that registry), or from
``ghcr.io`` for a public image; the source comes from GitHub.

Browser Use runs the user's own Chrome from the container. On the first
browser call ``spearka-chat`` starts ``controller.py`` from ``/run/spearka-browser``
(the image's copy, refused when it is not root's own), which filters the
tools and starts Playwright's MCP server in extension mode; that server
listens on ``127.0.0.1`` of the host network for the SPEARKA Chrome extension
(:ref:`browser`).
The launcher registers a temporary native messaging host, ``ch.spearka.chrome``
(``spearka-chrome/host/native_messaging.py``, copied outside every bind), and
starts its watcher; it hands the pairing address over to the extension
through ``docker exec`` of ``show_pairing.py`` only once the user allows it
(:ref:`uml_seq_browser`).

.. _uml_deployment_images:

Image tiers
-----------

.. raw:: html

   <div class="uml-diagram" style="overflow-x: auto; text-align: center">

.. raw:: html
   :file: svg/deployment-images.svg

.. raw:: html

   </div>

.. only:: latex

   .. image:: /uml/svg/deployment-images.svg

.. rst-class:: center

*The image tiers and what each layer carries*

``scripts/docker/build-tiered.sh`` builds the chain harness, base,
project. ``docker/Dockerfile.harness`` gives four targets: ``runtime`` (the
system libraries, ``llama-server`` and the embedding
models), ``tools`` (``tunnel-client``), ``code`` (the programs of
``/opt/spearka/bin``, the client data files, the entrypoint, the in-container
commands and ``/run/spearka-browser``, Playwright's MCP server and the SPEARKA
Chrome extension built from ``src/client/browser/playwright/``) and ``harness``, the three together, the only redistributable
image. ``docker/Dockerfile.base`` and ``docker/Dockerfile.project`` build
*content* images (``<tag>-content``) from contexts staged by the
``spearka-tools stage-*`` programs, and ``docker/Dockerfile.code`` lays the
``tools`` and ``code`` images on each as the last layers. Notice the
order: the code, which changes often and weighs a few MB, sits above tens of
GB of content, so a new harness is one new layer to push and pull, and the
launcher keeps its index volume, keyed on the ``spearka.content`` label.
``docker/Dockerfile.claude`` (``scripts/docker/add-claude.sh``) optionally
adds Claude Code on top of any of these images.
