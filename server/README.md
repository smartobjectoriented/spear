# server/ — the generic server side of SPEARKA

What runs on the machine that holds the GPU. Public, and deliberately
ignorant of any particular deployment: every path, port and size comes from
configuration that lives outside this checkout.

```
inference/serve.sh              run llama.cpp from configuration
inference/install-llamacpp.sh   build it, with CUDA, where serve.sh expects it
inference/render-unit.sh        the systemd unit that supervises serve.sh
scripts/fetch-model.sh          fetch a GGUF, shards and all
scripts/fetch-embed-models.sh   fetch the embedding GGUF (BAAI/bge-m3 by default)
scripts/serve-embed.sh          the embedding endpoint the worker relays to
scripts/build-llama.sh          build the llama-server that serves the embeddings
registry/run-registry.sh        the private registry workstations pull images from
runtime/manifest.json           every pinned version, and the serving profile
config/server.conf.example      what a deployment must say
config/gpu.conf.example         which card it may use
embed/                          the embedding worker's boundary — see its README
```

`scripts/bootstrap-runtime.sh` rebuilds a host's whole runtime from this tree
and the manifest; `doc/source/model/inference_host.rst` is the procedure, from
an empty machine to a verified server.

## One repository, one commit

The client and the server version together, on purpose. The two halves talk over
a wire protocol, and a protocol change that is one commit on one side and
another commit on the other is a protocol that can be half-deployed. Here,
"client commit X is tested against server commit X" is a statement about a
single hash. Neither a submodule nor a second repository can say that without
a pointer somebody has to remember to move.

## The boundary

The client owns what the answer means: retrieval semantics, corpus identity,
the vector database, the agent runtime, standards handling, and orchestration
of the remote host.

The server owns what the machine does: starting the inference process,
loading weights, choosing a GPU, encoding.

The client (`src/client/`) must never depend on the server (`src/server/`,
`server/`): no client source includes a server header. Tests may look at
both sides — that is what validating a contract means — but nothing in the
client runtime may depend on the server tree being present.

## Runtime assets live outside the checkout

Weights, CUDA build trees, caches, logs and the real configuration are not in
Git and are not under it:

```
~/spearka/                     this checkout          (tens of MB)
~/spearka-runtime/
    models/gguf/             weights
    llama.cpp/               build tree
    embed/                   the embedding worker, built, and its launcher
    models/embed/            the embedding models (GGUF)
    log/
    config/                  server.conf, gpu.conf — the real ones
```

The tracked code assumes nothing about those locations beyond what
configuration tells it. A repository that also holds 80 GB of weights is a
repository nobody can clone.

## Nothing here names a machine

No hostname, no address, no username, no key path, no GPU UUID, no model
path. Those belong to `~/spearka-runtime/config/`, which no `git add` can
reach. A test checks this tree for them, so the check survives the people who
remember why it matters.
