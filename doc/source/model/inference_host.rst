.. _inference_host:

=============================
Setting up an inference host
=============================

This chapter builds, from an empty machine, the host that serves the model to
every SPEAR client: ``llama-server`` with the profile's model, supervised by
systemd, reachable through SSH, with the embedding worker beside it.  Follow
it in order; each step ends with a check, and the next one assumes it passed.

The figures quoted are those of the reference deployment.  :ref:`runtime_bootstrap` explains *why* the runtime is built the
way it is; this page is the procedure.

.. contents:: Steps
   :local:
   :depth: 1

What you are building
=====================

.. code-block:: text

   GPU host                                         each client
   ─────────────────────────────────────────        ───────────────────────
   ~/spear/            checkout (tens of MB)        spear-chat --reds
   ~/spear-runtime/                                   │  SSH tunnel
     llama.cpp/        pinned build                   │  127.0.0.1:8082
     models/gguf/      the weights, 46 GiB            ▼
     embed/            embedding worker        ◄──── ssh … run-worker.sh
     models/embed/     embedding GGUFs                   (spear-embed-server)
     config/           server.conf, gpu.conf
     log/
   spear-inference.service ─► serve.sh ─► llama-server 127.0.0.1:<port>

The server listens on ``127.0.0.1`` only.  Clients never reach it over the
network: they open an SSH tunnel, and the embedding worker is started per
request over SSH; the embedding endpoint it relays to listens on loopback
too.  Nothing on the host is exposed but ``sshd``.

1. Host prerequisites
=====================

.. list-table::
   :header-rows: 1
   :widths: 24 38 38

   * - Item
     - Requirement
     - Reference deployment
   * - GPU
     - enough VRAM for the weights **and** the KV cache (below)
     - RTX PRO 6000 Blackwell, 96 GB (97.9 GB usable)
   * - NVIDIA driver
     - recent enough for the CUDA toolkit llama.cpp is built with
     - 595.84
   * - CUDA toolkit
     - ``nvcc`` ≥ 12.8, which is the first to target Blackwell (``sm_120``)
     - 13.1, at ``/usr/local/cuda``
   * - OS
     - a systemd Linux
     - Ubuntu 26.04
   * - Packages
     - ``git``, ``cmake``, ``build-essential``, ``pkg-config``, ``jq``,
       ``curl``, ``wget``, ``openssl``, ``docker`` (for the image registry)
       and the libraries the embedding worker links: ``libcurl4-openssl-dev``,
       ``libpcre2-dev``, ``libsqlite3-dev``, ``libxml2-dev``, ``libssl-dev``,
       ``libgc-dev``.  The bootstrap names those it misses.
     -
   * - Disk, under the account's home
     - ~52 GB: model 49 GB, embedding models 1.2 GB, llama.cpp build 1 GB,
       the worker's build
     -
   * - RAM
     - not critical once the weights are on the GPU
     - 46 GB
   * - Account
     - one account that owns the checkout and the runtime
     - see below

**Sizing the GPU.**  The profile serves Qwen4-35B-A3B Q8_0: 46 GiB of
weights, and the KV cache of three 1 048 576-token slots beside them.
Measured: 91 of 97.9 GB in use.  On a smaller card, lower ``SPEAR_SERVER_CTX``
(step 4).

**The account.**  Everything below lives in one account's home and needs no
root, except installing the system unit (step 6).  On a machine shared with
other people *under the same account*, the isolation is a matter of
discipline rather than permissions: pin the card by UUID (step 3), keep every
cache inside ``~/spear-runtime`` (step 7), and never stop a process you did
not start by pattern — ``pkill -f`` matches other people's command lines, and
its own.

Check:

.. code-block:: console

   $ nvidia-smi --query-gpu=name,uuid,driver_version,memory.total --format=csv
   $ /usr/local/cuda/bin/nvcc --version | tail -1
   $ df -h ~

2. The checkout
===============

.. code-block:: console

   $ git clone https://github.com/smartobjectoriented/spear.git ~/spear
   $ cd ~/spear && git checkout <release>

Deploy a **release**, not whatever ``main`` holds (:ref:`release_process`).
The host runs its launcher from this checkout, so it must stay a clean
checkout of a known commit: never edit a file in it on the host.  A launcher
that matches no commit is a deployment nobody can reproduce.

3. The runtime
==============

Find the UUID of the card this deployment may use, then let the bootstrap
build everything the manifest describes:

.. code-block:: console

   $ nvidia-smi -L
   GPU 0: NVIDIA RTX PRO 6000 Blackwell … (UUID: GPU-xxxxxxxx-…)

   $ cd ~/spear
   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --gpu GPU-xxxxxxxx-… --dry-run
   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --gpu GPU-xxxxxxxx-…

The dry run says what it would do and writes nothing.  The real run clones
and builds the pinned llama.cpp, downloads the model file at its pinned
revision, builds the embedding worker from this checkout and fetches the
embedding models, and writes
``config/server.conf`` and ``config/gpu.conf``.  It is idempotent: interrupt
it, run it again, and it keeps what is already correct.

**Pin the card**, even on a single-GPU host.  Unpinned, ``llama-server``
spreads its layers over every visible card, which on a shared host means
somebody else's.

Check, and prove the weights byte for byte once:

.. code-block:: console

   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --verify
   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --verify --checksum

``--verify`` exits 0 only when the runtime satisfies the manifest, and ends
with the exact command line the launcher would run.

4. The configuration
====================

``~/spear-runtime/config/server.conf`` is generated once from the profile and
is the deployment's from then on; no later bootstrap overwrites it.  Every key
is described in ``server/config/server.conf.example``.  The ones to review:

``SPEAR_SERVER_CTX=3145728`` and ``SPEAR_SERVER_PARALLEL=3``
   The total context, shared by the slots: three sessions at once, each with
   the model's full trained window of 1 048 576 tokens.  Fewer tokens or
   fewer slots fit a smaller card.

``SPEAR_SERVER_NATIVE_CTX=1048576`` and ``SPEAR_SERVER_ARCH=qwen4exp``
   The trained length and the model architecture.  They matter only when a
   slot's window (``SPEAR_SERVER_CTX / SPEAR_SERVER_PARALLEL``) exceeds the
   trained length: ``serve.sh`` then adds YaRN RoPE scaling **and** overrides
   ``qwen4exp.context_length``, because ``llama-server`` caps each slot at the
   trained length it reads from the GGUF.  YaRN is static — it applies to
   short prompts too — which is why it is switched on only past that length.

``SPEAR_SERVER_PORT=8010``, ``SPEAR_SERVER_HOST=127.0.0.1``
   Keep the host on loopback.  Clients use the port in their tunnel (step 8).

``SPEAR_SERVER_NCPUMOE=0``
   Everything on the GPU.  Unset, it is guessed from the model's file name.

``SPEAR_SERVER_MODEL_ARGS``
   The model card's sampling and thinking flags, from the manifest's
   ``model_flags``; ``--verify`` checks that the launcher still emits them.

5. First run, in the foreground
===============================

Get it serving by hand before supervising it — a unit that restarts a
misconfigured server hides the error behind a restart loop:

.. code-block:: console

   $ SPEAR_SERVER_ROOT=~/spear-runtime ~/spear/server/inference/serve.sh

It prints the card it pinned and, past the trained length, the YaRN factor.
Loading takes a minute or two.  From a second shell:

.. code-block:: console

   $ until curl -sf http://127.0.0.1:8010/health >/dev/null; do sleep 2; done
   $ curl -s http://127.0.0.1:8010/props | jq .default_generation_settings.n_ctx
   1048576

Stop the server with Ctrl-C.

6. Supervision
==============

A **system** unit is the one that survives reboots and logouts without
changing how the machine treats the account.  ``render-unit.sh`` adapts the
template for it — account, home, boot target — and prints the result:

.. code-block:: console

   $ ~/spear/server/inference/render-unit.sh --system --account "$USER" \
         | sudo tee /etc/systemd/system/spear-inference.service >/dev/null
   $ sudo systemctl daemon-reload
   $ sudo systemctl enable --now spear-inference

Add ``--log ~/spear-runtime/log/serve.log`` to send the output to a file
instead of the journal, and ``--root DIR`` when the runtime is not
``~/spear-runtime``.  The unit starts ``serve.sh`` from the checkout
``render-unit.sh`` belongs to.  The unit holds **no serving decision**: model, port,
context and card all stay in ``config/``, so changing one is an edit there and
a restart, never an edit of the unit.

A user unit (``render-unit.sh --user`` into ``~/.config/systemd/user/``) needs
no root, but survives a logout only with ``loginctl enable-linger`` — a
decision for the host's administrator.  ``server/inference/README.md`` weighs
the two.

At boot the NVIDIA driver can come up after the service.  ``serve.sh``
therefore waits for the configured card (``SPEAR_SERVER_GPU_WAIT``, 300 s by
default) and exits rather than start llama-server without it: llama.cpp would
otherwise serve the whole model from the CPU, two orders of magnitude slower,
while ``/health`` answers ``ok``.  ``SPEAR_SERVER_NGL=0`` serves from the CPU on
purpose.

``active`` means *started*, not *serving*; wait on ``/health`` as in step 5.
Day to day:

.. code-block:: console

   $ sudo systemctl restart spear-inference
   $ systemctl status spear-inference
   $ sudo journalctl -u spear-inference -f          # or tail the --log file

7. The embedding worker
=======================

Clients offload corpus indexing to this host's GPU.  The bootstrap already
built the worker (``spear-embed-server``), fetched the embedding models into
``~/spear-runtime/models/embed`` and wrote the launcher,
``~/spear-runtime/embed/run-worker.sh``, which pins the same card.  The worker
is not a daemon: each client request starts it over SSH and it exits when
done.  It computes nothing itself: it relays to this host's ``/v1/embeddings``
endpoint, ``SPEAR_EMBED_URL`` when that is set, else a ``llama-server`` in
router mode that the launcher starts on loopback with the runtime's models
(``server/scripts/serve-embed.sh``) and that later requests reuse.

Prove it end to end — the real launcher, the real protocol, one text:

.. code-block:: console

   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --verify --probe

The first probe starts the embedding endpoint and loads ``BAAI/bge-m3``
(1.2 GB, FP16 GGUF).  The client side of the worker is in step 8; the
protocol is in ``server/embed/README.md``.

8. Client access
================

Each colleague needs an SSH key accepted by the host account
(``~/.ssh/authorized_keys``) and a host entry on their machine:

.. code-block:: text

   # ~/.ssh/config
   Host spear-host
       HostName <host address>
       User <account>
       IdentityFile ~/.ssh/<key>
       IdentitiesOnly yes

``IdentitiesOnly`` matters on hosts with a low ``MaxAuthTries``: without it
ssh offers every key it has and is disconnected before the right one.

**The model.**  On the client, ``local.conf`` in the configuration directory
(``~/.config/spear/local.conf``, from ``client/local.conf.template``):

.. code-block:: sh

   REDS_HOST=spear-host
   REDS_PORT=8010
   REDS_MODEL=qwen4

Without an ``~/.ssh/config`` entry, ``SPEAR_REDS_KEY`` names the key, and the
launcher offers it alone (``IdentitiesOnly``).

``spear-chat --reds`` then opens the tunnel ``127.0.0.1:8082 → host:8010``
itself and checks that something answers.  A container client uses the same
tunnel with ``SPEAR_API_BASE=http://127.0.0.1:8082/v1``
(:ref:`container_run`).  By hand:

.. code-block:: console

   $ ssh -o ExitOnForwardFailure=yes -L 8082:localhost:8010 -N -f spear-host
   $ curl -s http://127.0.0.1:8082/v1/models

**The embedder.**  Two files in the configuration directory
(``~/.config/spear``; ``client/active-embed-remote-cmd.conf.example``
describes them):

.. code-block:: text

   active-embed-remote.conf       line 1: spear-host
                                  line 2: extra ssh options, if any
   active-embed-remote-cmd.conf   ~/spear-runtime/embed/run-worker.sh

A leading ``~/`` is expanded on the host.  Indexing (``/reindex``,
``spear-chat corpus index``) then encodes on the host's GPU.

9. Verifying the whole
======================

.. code-block:: console

   host   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --verify --probe
   host   $ curl -s http://127.0.0.1:8010/props | grep -o '"n_ctx":[0-9]*'
   client $ spear-chat --reds          # the banner shows the model and the window

What the reference deployment measures:

.. list-table::
   :widths: 50 50

   * - VRAM in use
     - 91 of 97.9 GB: three 1 048 576-token slots and the embedding endpoint

10. The image registry
======================

Workstations pull the SPEAR images (:ref:`container_run`) from a private
registry on this host, a ``registry:2`` container behind TLS and a password:

.. code-block:: console

   $ server/registry/run-registry.sh --host <host name> --san <short name> --san <address>

It keeps the images in ``~/spear/registry/data`` and creates what is missing
beside them: a self-signed certificate in ``certs/`` and an account in
``auth/htpasswd``, whose generated password it prints once.  Workstations get
``certs/domain.crt`` as ``registry-ca.crt`` in the project's ``spear-private/``,
which ``scripts/spear-client-setup.sh`` trusts.  A rerun keeps both and only restarts
the container.

11. Updating and rolling back
=============================

An update is a new release of the checkout, then whatever the manifest now
says, then a restart:

.. code-block:: console

   $ cd ~/spear && git fetch && git checkout <new-release>
   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime --dry-run
   $ scripts/bootstrap-runtime.sh --root ~/spear-runtime
   $ sudo systemctl restart spear-inference

The dry run shows whether the release moved the llama.cpp pin or the model;
if it did not, the bootstrap only verifies.  ``config/`` is never rewritten,
so a key a new release introduces has to be added by hand — its release notes say so, and ``--verify`` reports the command
line it would now produce.

**Before editing** ``server.conf``, copy it: ``cp -p server.conf
server.conf.bak-<what>-<date>``.

**To roll back**, check out the previous release, run the bootstrap (a moved
pin is rebuilt, a kept one is left alone), restore the configuration backup
if the change touched it, and restart.  Weights of a previous model are not
kept: a rollback across a model change downloads them again.

If the harness itself also runs on this host
============================================

Everything above is the server side.  A host that *also* runs ``spear-chat``
needs what any client needs to sandbox commands — unprivileged user namespaces
for ``bubblewrap`` (Ubuntu 24.04 restricts them through AppArmor and needs a
``bwrap`` profile) and delegated cgroup controllers, which a plain SSH session
does not have.  :ref:`operations` lists the symptoms, and
:doc:`/harness/sandbox` and :doc:`/harness/resource_control` the mechanisms.
