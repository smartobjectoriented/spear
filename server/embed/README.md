# Embedding worker

The client offloads corpus embedding to a machine with a GPU. This directory
is what that machine runs: a wire format and a worker that speaks it. The
sources live under `src/`:

    src/include/common/sp_embed_protocol.h, src/common/sp_embed_protocol.cpp
                             EmbedProtocol: the format, and the whole
                             contract, shared with the client.
    src/include/server/embed/worker.h, src/server/embed/worker.cpp
                             spearka-embed-server: one request in, one
                             response out, then exit.

The worker computes nothing itself. It relays the request to the
OpenAI-compatible `/v1/embeddings` endpoint of its own host — a
`llama-server` in router mode serving the GGUF embedding models
(`server/scripts/serve-embed.sh`) — and returns the vectors in the protocol's
format.

## The boundary

The client decides what an embedding **means**; this worker decides where a
machine computes it.

| | decided by | travels how |
|---|---|---|
| model identifier | client | in the request |
| prefix (document or query) | client | in the request |
| max sequence length | client | in the request |
| normalisation | client | in the request |
| batch size | client | in the request |
| `trust_remote_code` | client | in the request |
| endpoint | **server** | `SPEARKA_EMBED_URL` |
| device (cuda/cpu) | **server** | `SPEARKA_EMBED_DEVICE`, else autodetected |
| which card | **server** | `SPEARKA_GPU_UUID` |

There is **no model registry here**, no default prefix, and no per-model
branch. That is the point. An earlier worker imported the client's module on
the GPU host and read the client's registry from whichever copy was installed
there — so the prefix, the cap and the normalisation were decided by a file
nobody was comparing against the client's. A collection filled with two
different prefixes is inconsistent in a way no later query reports: results
merely get worse.

## Installing it

`scripts/bootstrap-runtime.sh` does all of it on an inference host
(`--skip-model --skip-llama` for the embedding part alone): it builds
`spearka-embed-server` from the checkout, fetches the
manifest's default embedding models (`embedding.default_models`) into
`<runtime>/models/embed`, and writes
the launcher `<runtime>/embed/run-worker.sh`. The launcher pins the card
named in `<runtime>/embed/gpu.conf` and, unless `SPEARKA_EMBED_URL` names an
endpoint already, starts the runtime's `llama-server` on loopback with those
models (it is reused by later requests) before it runs the worker.

By hand, the same thing is:

```sh
make                                              # bin/spearka-embed-server
server/scripts/fetch-embed-models.sh ~/spearka-runtime/models/embed
SPEARKA_EMBED_MODELS_DIR=~/spearka-runtime/models/embed \
    server/scripts/serve-embed.sh --detach        # prints the endpoint's URL
```

The models and their revisions, sizes and hashes are pinned in
`server/runtime/manifest.json` (`embedding.models`): `BAAI/bge-m3` and
`intfloat/multilingual-e5-large`, as 16-bit GGUF conversions served under the client registry's names. The client refuses an
endpoint that does not list the model it asks for.

Then tell the client where it is. Destination and worker command are separate
because they are separate facts — a destination with no command is a
misconfiguration the client reports by name:

```sh
# on the client, in the configuration directory
echo 'operator@gpu-host'                       > ~/.config/spearka/active-embed-remote.conf
echo '~/spearka-runtime/embed/run-worker.sh'     > ~/.config/spearka/active-embed-remote-cmd.conf
```

or `SPEARKA_EMBED_REMOTE` and `SPEARKA_EMBED_REMOTE_CMD` in the environment. A
leading `~/` is expanded by the remote shell, so the command can name a path
in the remote account without the client knowing its home directory. Every
other word is quoted: a path with a space stays one word and a semicolon
cannot start a second command.

Verify without indexing anything, on the host:

```sh
scripts/bootstrap-runtime.sh --root ~/spearka-runtime --verify --probe
```

or from the client, through ssh:

```sh
jq -nc '{spearka_embed_protocol: 1, model: "BAAI/bge-m3", texts: ["hello"],
         prefix: "", max_seq_length: 1024, normalize: true, batch_size: 16,
         trust_remote_code: false}' \
  | ssh operator@gpu-host '~/spearka-runtime/embed/run-worker.sh' | head -1
```

A conforming worker answers with a JSON header line whose `status` is `ok`.

## Server-side configuration

| variable | meaning |
|---|---|
| `SPEARKA_EMBED_URL` | base URL of this host's embedding endpoint. |
| `SPEARKA_EMBED_DEVICE` | force `cuda` or `cpu`. Otherwise cuda when the host has a card. |
| `SPEARKA_GPU_UUID` | pin one card on a shared host. A UUID, not an index — an index changes across reboots and with the enumeration order. |

The worker is deliberately **not a daemon**: no port to expose on a shared
host, no service to supervise, and it dies with the ssh channel that started
it. The endpoint it relays to listens on loopback only. The client sends large
batches — `SPEARKA_EMBED_REMOTE_BATCH`, 20000 texts by default — rather than one
request per chunk.

## Versioning

`spearka_embed_protocol` is carried and checked in **both** directions. A
mismatch is refused, naming both numbers; it is never negotiated down. Deploy
the worker and the client together.

The failure this rules out is the quiet one: two sides that still parse each
other's bytes while disagreeing about who applies the prefix would produce
vectors that are subtly wrong and perfectly well-formed.

## Failure

Every failure is a JSON header line on stdout and a non-zero exit, so a client
gets something it can act on rather than an error that is indistinguishable
from "this command is not a worker".

| `kind` | exit | meaning |
|---|---|---|
| `protocol` | 3 | the two sides disagree. No retry will help. |
| `encoding` | 4 | understood, and this machine could not do it. |

## Vectors and earlier indexes

The GGUF models served by `llama-server` do not reproduce, bit for bit, the
vectors of the PyTorch models the Python implementation computed with. An
index built before the port is rebuilt, never extended
(`doc/source/using/retrieval.rst`).

`src/server/tests/test_embed_worker.cpp` checks the worker against a stand-in
endpoint: the request it sends, the header and body it writes, and the
failures it reports.
