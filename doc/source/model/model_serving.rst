.. _model_serving:

=============
Model serving
=============

The model runs on one GPU host.  ``llama-server`` exposes an OpenAI-compatible
API on ``127.0.0.1`` only, and clients reach it through an SSH tunnel.  How to
build that host is :ref:`inference_host`; this page explains what it serves
and why.  What the client does with the endpoint — the backend it selects,
the ports, the sampling it sends, the smoke test — is :ref:`backends`.

Current profile
===============

The checked-in model profile in ``server/runtime/manifest.json`` names Qwen4-35B-A3B, a mixture of
experts with about 3.8B parameters active per token, in Q8_0, three shards of
49 GB in all, on a 96 GB card.  ``server/inference/serve.sh``
turns the deployment's ``config/server.conf`` into a command line. The following is an earlier three-slot reference configuration, not the current manifest default:

.. code-block:: console

   llama-server
       --model <runtime>/models/gguf/Qwen4-35B-A3B-Q8_0-00001-of-00003.gguf
       --ctx-size 786432
       --parallel 3
       --n-gpu-layers 99
       --flash-attn on
       --cache-type-k q8_0  --cache-type-v q8_0
       --host 127.0.0.1  --port 8010
       --jinja
       --threads 16

The reference deployment points ``SPEAR_SERVER_LLAMA_BIN`` at a wrapper that
adds the model card's sampling settings: ``--reasoning-format auto
--no-reasoning-preserve``, ``--temp 1.0 --top-p 0.95 --top-k 20 --min-p 0``.
It sets no reasoning effort: the card's default (high) applies, and the
Qwen4 template refuses a request that turns thinking off
(``enable_thinking=false``, as SPEAR's planning call does) while the server
also names an effort.

The flags that matter
=====================

``--jinja``
   Required.  It enables the model's chat template, and with it native tool
   calling.  Without it the assistant loses structured tool calls entirely.

``--n-gpu-layers 99``
   Everything on the card.

``--cache-type-k q8_0 --cache-type-v q8_0``
   Quantised KV cache.  Buys context length at a small quality cost.

``--ctx-size 786432`` with ``--parallel 3``
   ``llama-server`` divides the context between its slots, so this is three
   slots of 262144 tokens each, well within the 1048576 tokens the model was
   trained at.  A slot longer than the trained length would be served with
   YaRN:
   ``serve.sh`` adds the RoPE scaling and overrides the GGUF's
   ``context_length`` when ``SPEAR_SERVER_CTX`` exceeds
   ``SPEAR_SERVER_NATIVE_CTX``, because ``llama-server`` otherwise caps each
   slot at the trained length.  YaRN is static and would touch every short
   prompt too, so it is switched on only past that length.  The
   :term:`harness` still truncates long tool outputs at ``max_output_chars``
   (10 000 by default) so a single verbose build log cannot evict the
   conversation.

``--parallel``
   Concurrent sessions.  Three slots let several people, or a benchmark and a
   person, use the server at once: each runs at about 28 tokens/s instead of
   38 for one slot alone, for about 84 tokens/s in all, and the card keeps
   room to spare (about 57 GB of 96).  Set ``SPEAR_SERVER_CTX`` to the number
   of slots times the per-slot window, since the context is shared.

The launcher holds no flag values
=================================

``serve.sh`` contains no context size, no model path and no thread count,
and its port fallback (8080) is not the profile's.  Those come from ``<runtime>/config/server.conf``, or from
``SPEAR_SERVER_*`` in the environment; ``server/config/server.conf.example``
documents every key.  The script itself contributes only what is a property of
the *build* rather than of a deployment:

``--cache-type-k q8_0 --cache-type-v q8_0``
   the quantised KV cache;

``--flash-attn``
   unconditional;

``--jinja``
   required for the chat template and therefore for tool calling;

the YaRN flags
   derived from ``SPEAR_SERVER_CTX``, ``SPEAR_SERVER_NATIVE_CTX`` and
   ``SPEAR_SERVER_ARCH`` as above.

Context size has no built-in default at all: it must be stated by the
deployment rather than inherited from whichever launcher happens to run.

Changing the model or the adapter
=================================

Both are keys of ``server.conf`` — ``SPEAR_SERVER_MODEL`` and
``SPEAR_SERVER_LORA`` (``none`` for the base model) — followed by a restart of
the service.  ``serve.sh`` refuses to start on an unreadable model, and serves
the base model, saying so, when the adapter is unreadable.

Service placement
=================

On the host the server is ``spear-inference.service``, a system unit
(:ref:`inference_host`, step 6), so it sits in ``system.slice``:

.. code-block:: console

   $ cat /proc/$(systemctl show spear-inference -p MainPID --value)/cgroup
   0::/system.slice/spear-inference.service

This placement is load-bearing for the security model when the harness runs on
the same machine.  Sandboxed tool commands sit in transient scopes under
``user.slice/…/app.slice``.  The two trees are disjoint, so no memory limit,
OOM kill or task-limit hit inside a tool call can reach the model server.
:doc:`/harness/resource_control` verifies this explicitly.

Checking it from a client
=========================

The :ref:`smoke test <backends_smoke_test>` sends one request the way the
client's backend does and confirms that serving and the backend contract are both
healthy.

Profile versus observed deployment
==================================

The checked-in runtime manifest specifies SPEAR_SERVER_CTX=262144 and
SPEAR_SERVER_PARALLEL=1. The three-slot command above describes an earlier
reference deployment, not an invariant of the current manifest. A source-backed
session observed on 2026-12-11 reported Qwen4-35B-A3B Q8, a 1048576-token
context window from the server properties, and bounded thinking at 12288
reasoning tokens per model call. This is an observed session configuration,
not a claim that every installation uses it. Freeze the effective deployment
configuration, not just the model name, for reproducible experiments.
