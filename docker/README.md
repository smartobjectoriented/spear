# SPEAR harness in a container

Hands the whole assistant to someone else: the harness, its dependencies, the
embedder, a prebuilt retrieval index, the normative store and — when a build
asks for it — the corpus trees themselves. They point it at a model endpoint
and have the same state you do.

## What is in the image, and why

| | where | why |
|---|---|---|
| harness + venv | image | pinned, reproducible |
| **bge-m3 embedder** (4.3 GB) | image | downloading it on first run is a 4.3 GB surprise on a machine that may have no HF access |
| **ChromaDB index** (8.5 GB) | image, *if the building host has one* (private only) | re-indexing takes hours *and* needs every corpus tree present — the one thing a newcomer does not have |
| rules, skills, benches, notes | image, *if present* (public: tracked files only) | a deployment's own content; `build.sh` says which it found |
| **normative store** | image, *filtered by profile* | a harness that can bind a standard and no standard to bind answers every normative question from the source tree — the one failure this platform exists to prevent |
| workspace knowledge | image as **common state**, with `--knowledge` (private only); each user's own in the mounted state | what the team learned is given to every user, and what each user changes stays theirs |
| corpus trees | **mounted**, or baked with `--bake` | working copies change daily; baked is for the container that is handed over with nothing to mount |
| model weights | **neither** | the harness talks to an endpoint (`--endpoint`), it does not host a model |

## Get, run, update

The two commands a colleague needs, and the one a maintainer adds. None takes
an option: `client/local.conf` holds the settings — the registry, the shared
tarball directory, and what each tier bakes.

```sh
. ./env.sh                      # once per shell, from the tree root

spear-image get base            # pull from the registry, else load the shared tarball
spear-image run base --reds     # start a session against the model endpoint

spear-image update base         # rebuild from local.conf, refresh the tarball, try to push
spear-image get project         # the project image: base + a deployment's spear-private
spear-image update project
```

Run a session **from the tree it is about**: the launch directory selects the
corpus, and one launched from anywhere else opens on a directory with no index
and answers without retrieval (`--with <name>` attaches a registered corpus).

`get` is idempotent — an image already present is left alone. `update` rebuilds
**only**; re-indexing a corpus stays a separate, deliberate step (`spear-index`
on the host, then `update`), because it takes hours and is not what a rebuild
is for.

Two settings in `local.conf` say where an image lives, tried in this order:

- `SPEAR_REGISTRY_IMAGE` — the registry repository `get` pulls from and
  `update` pushes to. Unset, both fall back to the tarball.
- `SPEAR_SHARE_DIR` — a directory of `spear-<tier>-<version>.tar.zst` tarballs
  a colleague can reach. Defaults to the SPEAR tree's parent.

The tiers themselves — `harness` → `base` → `project` — and what each carries
are below under the lower-level `build` commands.

The harness code is the last layer of every tier. Each tier is first built as
a content image, `<tag>-content`, on the code-free `spear:<version>-runtime`,
and `docker/Dockerfile.code` lays `spear:<version>-code` on it. A change to the
code alone is then `spear-image build code`: it re-lays the code on the
content images already built, and a pull fetches that one small layer instead
of the whole image. Content tools (Claude Code through `add-claude.sh`, say)
go on the `-content` image, followed by `build code`.

## Managing images

From the repository root, once per shell:

```sh
. ./env.sh                                # puts scripts/ on PATH
spear-image build private                 # spear:<version>-private
spear-image build public                  # spear:<version>-public
spear-image list
spear-image run private -- --auto
spear-image save private                  # -> spear-private.tar.zst
spear-image erase private --cache         # image and the build cache holding its layers
```

`spear-image --help` lists the rest. It only drives the scripts in
`scripts/docker/`, which keep every rule below.

## Three profiles

The image can carry a normative store and the corpus trees themselves, which
is what makes it something you hand over rather than something you mount into.
What it may carry is a per-build decision, and it defaults to the safe one.

```sh
scripts/docker/build.sh --profile public
scripts/docker/build.sh --profile reds --bake so3,so3-doc,acme-firmware
scripts/docker/build.sh --profile private --bake so3,acme-firmware
```

**`public`** (the default) takes only normative documents that declare
themselves `PUBLIC`, and of rules, skills, benches and notes only what the
repository tracks: no retrieval index, no baked tree (`--bake` is refused),
nothing from a deployment's private tree. The build prints `WITHHELD` beside
whatever it left out. Safe to give to anyone.

**`reds`** is the image handed to the people of the institute, who have none
of the trees: the corpora `--bake` names (required), of the index only their
collections, of rules, skills and benches only what their scopes admit (from the
machine's own content tree, then the trees `SPEAR_CONTENT_TREES` lists, such as a
project checkout's `spear-private/`), `PUBLIC` normative documents only, no notes
corpus. The build prints `LEFT OUT` beside
each thing it cut. It goes to the institute's registry
(`reds-gitlab.heig-vd.ch:5050`, or the host `SPEAR_REDS_REGISTRY` names); `scripts/docker/push.sh`
refuses any other without `--allow-push`.

**`private`** takes everything this machine has — licensed documents, and
the original PDFs where the store retained them. The image is labelled
`redistributable=false` and `scripts/docker/push.sh` refuses to publish it without
`--allow-push`.

Which is which is never a list kept here. Each ingested document already
records `source_origin` and `raw_pdf_retained` in its manifest, and
`stage-standards.py` reads them: a list in this repository would have to name
a customer's standard in order to exclude it, would go stale on the next
ingestion, and would put the whole decision one forgotten edit away from
shipping a licensed PDF. A document that declares nothing is treated as
licensed.

The build says what it took and what it left:

```
   standards NIST-RS274NGC NISTIR6556  (PUBLIC)
   standards ACME-1234.5 2019-R2023  (LICENSED_STANDARD) — LEFT OUT of a public image
   standards binding dropped (… is not in this image) — the container opens unbound
```

The active binding travels only if the document it names travelled. A binding
pointing at an absent store is worse than none: the session opens looking
bound and answers from nothing. Where the image carries exactly one document,
the entrypoint binds it at startup — through the harness, so the fingerprints
are computed rather than fabricated.

## Baking the trees

`--bake` copies named registered corpora into the image, at the paths the
generated registry already resolves them to. Nothing is baked by default, and
a bind mount on `/corpora` still shadows whatever was, so a workstation keeps
behaving exactly as before.

A baked corpus must be **registered and indexed on the host first**: the image
ships the index, and a tree without its collection answers with no retrieval
at all. Registering the customer's pilot tree is therefore a prerequisite of
putting it in an image, not an alternative to it:

```sh
spear-corpus add acme-firmware "$SPEAR_PILOT_TREE"
spear-index "$SPEAR_PILOT_TREE"
scripts/docker/build.sh --profile private --bake so3,acme-firmware
```

When `--bake` is used the image registry is restricted to what the image
actually carries. Otherwise the recipient opens the container to a list of
twenty-two corpora they do not have.

## Handing it over

```sh
scripts/docker/push.sh ghcr.io/<org>/spear:<version>-public          # public: goes
scripts/docker/push.sh ghcr.io/<org>/spear-private:<version>-private
                                                       # private: refused
scripts/docker/push.sh --allow-push ghcr.io/<org>/spear-private:<version>-private
docker save spear:<version>-private | zstd -T0 -19 -o spear-private.tar.zst
```

The guard reads the label, not the tag: a tag gets retyped and shortened, a
label travels with the bytes through `docker save`, a registry and back. An
image not built by `build.sh` carries no label and is refused rather than
guessed at.

`--allow-push` on a private image is a decision about a licence and a
contract, not about a registry. It should cost a deliberate word.

## Run

```sh
scripts/docker/build.sh                                      # never `docker build`
scripts/docker/spear-docker.sh                               # reference layout
scripts/docker/spear-docker.sh --corpora ~/work --endpoint http://127.0.0.1:8082
```

A fully baked image needs nothing mounted:

```sh
docker run --rm -it \
  --security-opt seccomp=unconfined --security-opt apparmor=unconfined \
  --security-opt systempaths=unconfined \
  spear:<version>-public --endpoint http://host.docker.internal:8082
```

`build.sh` is not a convenience wrapper: the image is assembled from several
named build contexts, and a bare `docker build` fails on the first of them.

The reference layout binds your corpus roots and
`/opt/llm/spear` under `/corpora`. With `--corpora DIR`, that one directory
becomes `/corpora` and must hold the four names above (whichever you have).

## ChatGPT: `spear-connect`

ChatGPT reaches SPEAR through the MCP bridge (`client/cli/chatgpt_bridge.py`)
and OpenAI's Secure MCP Tunnel. The image carries the tunnel's `tunnel-client`,
pinned by version and checksum in `Dockerfile.harness`. The launcher binds the
SPEAR checkout it belongs to, read-write, at `/opt/llm/spear`, so the bridge
serves the checkout as it is on the host, with its git state:

```sh
spear                      # on the host, from anywhere
spear-connect              # in the container: bridge + tunnel, then the status
spear-connect status       # both ready? the mode, the checkout's commit
spear-connect logs [-f]    # $SPEAR_STATE_DIR/connect/logs/{bridge,tunnel}.log
spear-connect restart      # after a change to the bridge itself
spear-connect watch [ID]   # follow a session ChatGPT drives (read-only)
spear-connect stop
```

`spear-connect` is idempotent: run again, it starts nothing twice. A second
container on the same state is refused rather than given a second bridge.
Both programs run detached: closing an extra `docker exec` shell leaves them
up. Leaving the container's own shell, or `docker stop`, stops them first.

**Credentials.** The tunnel is the existing one on platform.openai.com: no
tunnel and no ChatGPT plugin is created. The first `spear-connect` (or
`spear-connect setup`) asks for the tunnel id and for a runtime API key with
*Tunnels Use*. The key is read without echo and kept in
`~/.spear/state/connect/control-plane.key`, mode 0600 in a 0700 directory.
`CONTROL_PLANE_API_KEY`, if set, is used instead and nothing is kept. The
bridge keeps its own token (`state/bridge/token`; a token from a bridge
started by hand is taken over). tunnel-client reads both from files, so no
secret reaches the image, the repository, a build argument, a command line or
a log. The bridge listens on 127.0.0.1 only.

**What ChatGPT may do** is decided here, never by ChatGPT. Sessions start
in the default `--safe` mode: SPEAR reads and proposes. To let ChatGPT have
SPEAR work on its own harness, choose the mode for that session explicitly:

```sh
spear-connect restart --ask    # edits and test runs, each approved in ChatGPT
spear-connect restart --auto   # no approval: a dedicated development session only
spear-connect restart --safe   # back to the default
```

The mode holds until the next restart that names another one. Neither mode
removes the sandbox: commands still run in bubblewrap, confined to the
working tree. ChatGPT itself cannot ask for a permission flag: the bridge
refuses them in `start_session`.

**Self-evolution.** Each session ChatGPT starts runs `spear-chat-source`: a
snapshot of the checkout's harness code, named by its content hash, on the
image's interpreter, index, rules and skills. A change SPEAR makes to its
harness takes effect in the next session, never in the one running, so a
broken edit cannot break the session that made it. The bridge runs from a
snapshot too: `spear-connect restart` picks up a change to the bridge. No
rebuild is needed for Python changes; a rebuild (`build-tiered.sh code`)
is only for the image's own scripts.

**Watching a session.** `spear-connect watch` follows the newest running
session ChatGPT started, and waits for one when there is none; `spear-connect
watch <id>` follows that one until it ends (ids: `list_sessions`, or the
directories under `state/bridge/sessions/`). It shows the console as SPEAR
prints it (model responses, tool calls and their results, refusals), the
messages ChatGPT sent, in place before the output they caused, and each
change of state (running, idle, exited). `--tail N` sets how much earlier
console is shown first (`-1`: all of it), `--once` prints and stops.

It only reads: the bridge's read-only tools (`list_sessions`, `read_output`,
`transcript`) over its loopback endpoint, with the bridge's token from
`state/bridge/token` (never printed), and the record of sent messages beside
the console. No listener is opened and nothing is sent to the session; Ctrl-C
ends the watcher alone. The messages are recorded by the bridge since the
version that writes `inputs.jsonl`; under an older bridge, until its next
`spear-connect restart`, the watcher shows each turn's request from the
audit instead, and an answer given mid-turn does not appear.

`watch` runs `client/cli/bridge_watch.py` from the checkout, standard library
only, so the checkout's `docker/spear-connect` has it before any rebuild:

```sh
docker exec -it <container> /opt/llm/spear/docker/spear-connect watch
```

The `spear-connect` installed in the image (`/usr/local/bin`) gains `watch`
at the next image build (`build-tiered.sh code`).

Testing without OpenAI: `SPEAR_CONNECT_LOCAL_PROXY=1 spear-connect` runs
tunnel-client's own local control plane, with no credential, and
`/tmp/spear-connect/proxy.json` names the MCP URL that reaches the bridge
through it.

## Corpus paths are relative, on purpose

`docker/projects.docker.json` is generated by `build.sh` from this machine's
`projects.json`; it is not in the repository, and a clone without one gets an
empty registry. It registers every corpus **relative** to `SPEAR_CORPUS_ROOT`
(`/corpora` in the image), where the workstation registry uses absolute paths
under `/home/operator`. That is what makes the same image
work for someone whose checkouts live elsewhere. `resolve_corpus_path()` leaves
absolute paths untouched, so the workstation keeps behaving exactly as before.

A tree you do not have is not an error: the entrypoint prints what resolved and
what did not, at startup, rather than letting a missing corpus show up three
questions later as an empty retrieval.

## The two flags that are not optional

```
--security-opt seccomp=unconfined --security-opt apparmor=unconfined
```

The harness runs **every** command inside bubblewrap and refuses to run any
without it. Docker's default seccomp profile blocks `clone(CLONE_NEWUSER)`, so
bwrap cannot start, and the failure surfaces as "sandbox unavailable" — which
reads like a broken harness rather than a missing run flag. `spear-docker.sh`
passes both, and the entrypoint checks bwrap first and says exactly this if it
cannot.

Neither flag grants the container new privileges on the host: both are about
letting an *unprivileged* namespace be created inside it. The sandbox is still
what confines the model's commands, and it is still doing its job.

## Refreshing the index

The baked index is a snapshot. To ship a newer one, re-index on the workstation
and rebuild the image — `chromadb/` is copied late in the Dockerfile, so only
that layer and the ones after it are rebuilt.

```sh
spear-index /path/to/tree        # updates chromadb/ on the workstation
scripts/docker/build.sh --profile private
```
