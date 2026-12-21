# SPEARKA harness in a container

Hands the whole assistant to someone else: the harness, its dependencies, the
embedder, a prebuilt retrieval index, the normative store and — when a build
asks for it — the corpus trees themselves. They point it at a model endpoint
and have the same state you do.

## What is in the image, and why

| | where | why |
|---|---|---|
| harness (`/opt/spearka/bin`) | image | built in the image from the checkout, reproducible |
| **embedder**: `llama-server` and the GGUF model `BAAI/bge-m3` (1.2 GB) | image | downloading them on first run is a surprise on a machine that may have no HF access |
| **browser**: SPEARKA Chrome's embedded Playwright, the extension and its pairing host (`/run/spearka-browser`) | every image | built from the reviewed source tree, nothing downloaded at launch; `spearka` extracts the extension for the user's Chrome (`spearka-chrome/README.md`) |
| **vector index** (8.5 GB) | image, *if the building host has one* (private only) | re-indexing takes hours *and* needs every corpus tree present — the one thing a newcomer does not have |
| knowledge (rules, skills, benches), notes | image, *if present* (public: tracked files only) | a deployment's own content; `build.sh` says which it found |
| **normative store** | image, *filtered by profile* | a harness that can bind a standard and no standard to bind answers every normative question from the source tree — the one failure this platform exists to prevent |
| workspace knowledge | image as **common state**, with `--knowledge` (private only); each user's own in the mounted state | what the team learned is given to every user, and what each user changes stays theirs |
| corpus trees | **mounted**, or baked with `--bake` | working copies change daily; baked is for the container that is handed over with nothing to mount |
| model weights | **neither** | the harness talks to an endpoint (`--endpoint`), it does not host a model |

## Get, run, update

The operator commands for colleagues and maintainers. No registry or build
flags are needed: `local.conf` in the configuration directory
(`~/.config/spearka`, or `SPEARKA_CONFIG_DIR`) holds the settings — the registry,
the shared tarball directory, and what each tier bakes.

```sh
. ./env.sh                      # once per shell, from the tree root

spearka-image get base            # pull from the registry, else load the shared tarball
spearka-image run base --reds     # start a session against the model endpoint

spearka-image update base         # rebuild from local.conf, refresh the tarball, try to push
spearka-image get project         # the project image: base + a project's spearka-private
spearka-image update project
spearka-image publish             # rebuild the code layer of base and project, then push
spearka-image pull project        # refresh an already installed project image
```

Run a session **from the tree it is about**: the launch directory selects the
corpus, and one launched from anywhere else opens on a directory with no index
and answers without retrieval (`--with <name>` attaches a registered corpus).

`get` is idempotent — an image already present is left alone. `update` rebuilds
**only**; re-indexing a corpus stays a separate, deliberate step (`spearka-chat corpus reindex`
on the host, then `update`), because it takes hours and is not what a rebuild
is for.

For a harness-only change, run `spearka-image publish` on the Docker build
host. It reuses the existing content images (or the installed images when
their content images are absent), builds the code once and publishes both
tiers. `publish base` or `publish project` selects just one. It requires
`SPEARKA_REGISTRY_IMAGE`, refuses missing or mismatched tiers, and delegates
private-image checks to `push.sh` without overriding them. A failed push is
reported as an error; the two registry tags are not updated atomically.

A colleague runs `spearka-image pull project` on their Docker host, then starts
a new container using the refreshed local tag. `pull base` and `pull all`
are also supported. Unlike `get`, `pull` always contacts the registry and
does not fall back to a tarball. Neither command removes existing containers,
local state or project checkouts.

Two settings in `local.conf` say where an image lives, tried in this order:

- `SPEARKA_REGISTRY_IMAGE` — the registry repository `get` pulls from and
  `update` pushes to; `publish` and `pull` require it. Unset, `get` and
  `update` use the tarball.
- `SPEARKA_SHARE_DIR` — a directory of `spearka-<tier>-<version>.tar.zst` tarballs
  a colleague can reach. Defaults to the SPEARKA tree's parent.

### Per-project configuration

Keep machine settings (common corpora, registry and shared archive directory)
in `~/.config/spearka/local.conf`. From a trusted project root run
`spearka-init --project-corpora a,b` (or `spearka-image init-project --project-corpora a,b`).
For an existing configuration, run `spearka-init --refresh`.
This installs `env.sh` and `image.env` in spearka-private, the project's
knowledge layer `spearka-private/client/knowledge/`, and the standalone
launcher and tunnel watcher in `spearka-private/scripts/`. Refresh migrates
the old flat script layout, moves a former top-level `rules.d`,
`skills`, `benches`, `projects.json` and `knowledge.sqlite3` under
`client/knowledge/`, and merges a former `engagement.env` into local.conf;
conflicting copies or assignments are refused. A project is found by its
`spearka-private/image.env` beside `local.conf`: a base spearka-private
(`spearka-init --base DIR`, which writes a commented local.conf) has none.

### Knowledge layers

Rules, skills, benches, corpus declarations (`rag/projects.json`) and
published knowledge (`rag/knowledge.sqlite3`) live in one layout,
`client/knowledge/`: the harness's in the checkout, a base's in
`<dir>/spearka-private/client/knowledge` (`spearka-init --base DIR`), a
project's in `<root>/spearka-private/client/knowledge`. Precedence is
harness < base < project, by relative file name. A base carries the
harness's knowledge, plus a base spearka-private's with
`spearka-image build base --private DIR` (or `update base --private DIR`;
DIR is the spearka-private or the directory holding it), and is then not
redistributable. A project image lays its project's knowledge over its
base's. Generated indexes go to `knowledge/index/base` and
`knowledge/index/project` of the image. `SPEARKA_RULES_DIR`,
`SPEARKA_SKILLS_DIR`, `SPEARKA_BENCH_DIR`, `SPEARKA_CONTENT_TREES`,
`SPEARKA_PROJECT_TREES` and `--tree` are gone: the variables are no longer
read. See `doc/source/using/knowledge_layers.rst`.
Distribute these non-secret files with the project. A colleague can
run `. spearka-private/env.sh; spearka --pull` without cloning SPEARKA. From that project or
any of its subdirectories, `spearka-image build project` finds the nearest such
file, loads it after the machine settings and automatically selects its
`spearka-private` directory, whose `client/knowledge` the project image
carries. Explicit build flags still take precedence.
The file is sourced as Bash; use it only in trusted checkouts.

For example, for OpenCN-NG:

```sh
# ~/opencn/opencn-ng/spearka-private/local.conf
export SPEARKA_PROJECT_CORPORA=opencn-ng,opencn-ng-linux,opencn-usr
# Optional: use a distinct tag for this project.
#export SPEARKA_PROJECT_NAME=opencn-ng
```

The corpora must already be registered and indexed on the build host.
Base and harness builds do not load project settings. `update project`
uses the same configuration as `build project`. Project selection also
applies to `get`, `pull`, `publish`, `inspect`, `run`, `save`, `push` and
`erase` when they select the project tier, and to the default `build code`.
For those selection operations, only the project name is used; registry
policy and archive locations remain machine-wide.

Without a name the existing `spearka:<version>-project` tag is preserved.
Set a unique `SPEARKA_PROJECT_NAME` to keep multiple projects on the same
host or registry: the local and registry tags become
`<version>-project-<name>` and the archive becomes
`spearka-project-<name>-<version>.tar.zst`. Run project commands from the
corresponding checkout. An explicit `--tag` is a one-off build override;
subsequent tier commands still select the configured name. For a named
image, use `spearka-image run project` or pass its explicit tag to `spearka --image`.

The tiers themselves — `harness` → `base` → `project` — and what each carries
are below under the lower-level `build` commands.

The harness code is the last layer of every tier. Each tier is first built as
a content image, `<tag>-content`, on the code-free `spearka:<version>-runtime`,
and `docker/Dockerfile.code` lays `spearka:<version>-code` on it. A change to the
code alone is then `spearka-image build code`: it re-lays the code on the
content images already built, and a pull fetches that one small layer instead
of the whole image. Content tools (Claude Code through `add-claude.sh`, say)
go on the `-content` image, followed by `build code`.

## Managing images

From the repository root, once per shell:

```sh
. ./env.sh                                # puts scripts/ on PATH
spearka-image build private                 # spearka:<version>-private
spearka-image build public                  # spearka:<version>-public
spearka-image list
spearka-image run private -- --auto
spearka-image save private                  # -> spearka-private.tar.zst
spearka-image erase private --cache         # image and the build cache holding its layers
```

`spearka-image --help` lists the rest. It only drives the scripts in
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
themselves `PUBLIC`, and of the knowledge and the notes only what the
repository tracks: no retrieval index, no baked tree (`--bake` is refused),
nothing from a deployment's private tree. The build prints `WITHHELD` beside
whatever it left out. Safe to give to anyone.

**`reds`** is the image handed to the people of the institute, who have none
of the trees: the corpora `--bake` names (required), of the index only their
collections, of the harness's knowledge (`client/knowledge`) only what their
scopes admit, `PUBLIC` normative documents only, no notes
corpus. The build prints `LEFT OUT` beside
each thing it cut. It goes to the institute's registry
(`reds-gitlab.heig-vd.ch:5050`, or the host `SPEARKA_REDS_REGISTRY` names); `scripts/docker/push.sh`
refuses any other without `--allow-push`.

**`private`** takes everything this machine has — licensed documents, and
the original PDFs where the store retained them. The image is labelled
`redistributable=false` and `scripts/docker/push.sh` refuses to publish it without
`--allow-push`.

Which is which is never a list kept here. Each ingested document already
records `source_origin` and `raw_pdf_retained` in its manifest, and
`spearka-tools stage-standards` reads them: a list in this repository would have to name
a customer's standard in order to exclude it, would go stale on the next
ingestion, and would put the whole decision one forgotten edit away from
shipping a licensed PDF. A document that declares nothing is treated as
licensed.

A licensed document whose manifest names its licensee (`/standard license ID
REV reds`, or `--licensed-to` at ingestion) also goes, without its PDF, into
that licensee's image: `--profile reds` for `reds`, the tiered base of
`SPEARKA_ENTITY`, or the tiered project image of `SPEARKA_PROJECT_NAME`
(`spearka-tools stage-standards --profile reds --licensee NAME`). Never into a
public one.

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
spearka-chat corpus add acme-firmware "$SPEARKA_PILOT_TREE"
spearka-chat corpus reindex acme-firmware
scripts/docker/build.sh --profile private --bake so3,acme-firmware
```

When `--bake` is used the image registry is restricted to what the image
actually carries. Otherwise the recipient opens the container to a list of
twenty-two corpora they do not have.

## Handing it over

```sh
scripts/docker/push.sh ghcr.io/<org>/spearka:<version>-public          # public: goes
scripts/docker/push.sh ghcr.io/<org>/spearka-private:<version>-private
                                                       # private: refused
scripts/docker/push.sh --allow-push ghcr.io/<org>/spearka-private:<version>-private
docker save spearka:<version>-private | zstd -T0 -19 -o spearka-private.tar.zst
```

The guard reads the label, not the tag: a tag gets retyped and shortened, a
label travels with the bytes through `docker save`, a registry and back. An
image not built by `build.sh` carries no label and is refused rather than
guessed at.

`--allow-push` on a private image is a decision about a licence and a
contract, not about a registry. It should cost a deliberate word.

## Run

```sh
scripts/docker/build.sh --profile private                    # never `docker build`
scripts/docker/spearka-docker.sh                               # this machine's registered trees
scripts/docker/spearka-docker.sh --endpoint http://127.0.0.1:8082/v1 --mount ~/soo/so3/build/tmp/toolchains
```

A fully baked image needs nothing mounted; the endpoint is `SPEARKA_API_BASE`:

```sh
docker run --rm -it \
  --cap-drop ALL --security-opt no-new-privileges \
  --memory 16g --memory-swap 16g --pids-limit 4096 \
  --network host -e SPEARKA_API_BASE=http://127.0.0.1:8082/v1 \
  spearka:<version>-public
```

`build.sh` is not a convenience wrapper: the image is assembled from several
named build contexts, and a bare `docker build` fails on the first of them.

`spearka-docker.sh` derives its binds from the registry: every registered
corpus, the repository and the current directory, each at its own absolute
path (CMake caches and toolchain paths are absolute), plus `--mount DIR` for
a tree a build needs that is not a corpus. Its other options are `--reds`,
`--endpoint URL` and `--state DIR`; anything after `--` goes to the harness.
The registry is bound read-write, so `/corpus add` in the container declares
the tree on this machine.

`spearka`, the launcher of a published image, does the same with the machine's
registry (`projects.json` of the configuration directory): every tree it
declares that this machine has is bound read-write at its own path, unless it
would cover the image, the state, the configuration directory, a system
directory or the whole home, and the file itself is bound read-write at
`/opt/spearka/machine-registry.json` (`SPEARKA_MACHINE_REGISTRY`), where
`/corpus add` writes. The image's registry wins on a name; the machine's adds
names. `SPEARKA_DOCKER_REGISTRY_MOUNTS=0` binds neither. A registry an earlier
container session kept in the state directory is merged into the machine's
at the next start and moved to `<state>/migrated-from-client/`.

## ChatGPT: `spearka-connect`

ChatGPT reaches SPEARKA through the MCP bridge (`src/client/bridge/chatgpt_bridge.cpp`, `spearka-chat bridge serve`)
and OpenAI's Secure MCP Tunnel. The image carries the tunnel's `tunnel-client`,
pinned by version and checksum in `Dockerfile.harness`. The launcher binds the
SPEARKA checkout it belongs to, read-write, at `/opt/llm/spear`, so the bridge
serves the checkout as it is on the host, with its git state:

```sh
spearka                      # on the host, from anywhere
spearka-connect              # in the container: bridge + tunnel, then the status
spearka-connect status       # both ready? the mode, the checkout's commit
spearka-connect logs [-f]    # $SPEARKA_STATE_DIR/connect/logs/{bridge,tunnel}.log
spearka-connect restart      # after a change to the bridge itself
spearka-connect watch [ID]   # follow a session ChatGPT drives (read-only)
spearka-connect stop
```

`spearka-connect` is idempotent: run again, it starts nothing twice. A second
container on the same state is refused rather than given a second bridge.
Both programs run detached: closing an extra `docker exec` shell leaves them
up. Leaving the container's own shell, or `docker stop`, stops them first.

**Credentials.** The tunnel is the existing one on platform.openai.com: no
tunnel and no ChatGPT plugin is created. The first `spearka-connect` (or
`spearka-connect setup`) asks for the tunnel id and for a runtime API key with
*Tunnels Use*. The key is read without echo and kept in
`~/.local/state/spearka/connect/control-plane.key`, mode 0600 in a 0700 directory.
`CONTROL_PLANE_API_KEY`, if set, is used instead and nothing is kept. The
bridge keeps its own token (`state/bridge/token`; a token from a bridge
started by hand is taken over). tunnel-client reads both from files, so no
secret reaches the image, the repository, a build argument, a command line or
a log. The bridge listens on 127.0.0.1 only.

**What ChatGPT may do** is decided here, never by ChatGPT. Sessions start
in the default `--safe` mode: SPEARKA reads and proposes. To let ChatGPT have
SPEARKA work on its own harness, choose the mode for that session explicitly:

```sh
spearka-connect restart --ask    # edits and test runs, each approved in ChatGPT
spearka-connect restart --auto   # no approval: a dedicated development session only
spearka-connect restart --safe   # back to the default
```

The mode holds until the next restart that names another one. Neither mode
leaves the container: commands still run with its rights and limits.
ChatGPT itself cannot ask for a permission flag: the bridge
refuses them in `start_session`.

**Self-evolution.** Each session ChatGPT starts runs `spearka-chat-source`: a
snapshot of the checkout's build (`bin/`) and the data files beside its
sources, named by its content hash, on the image's libraries, index and
knowledge. A change SPEARKA makes to its harness takes effect in the next
session once the checkout is rebuilt (`cmake --build build`), never in the
one running, so a broken edit cannot break the session that made it. The
bridge runs from a snapshot too: `spearka-connect restart` picks up a change to
the bridge. No image rebuild is needed for a harness change; a rebuild
(`build-tiered.sh code`) is only for the image's own scripts.

**Watching a session.** `spearka-connect watch` follows the newest running
session ChatGPT started, and waits for one when there is none; `spearka-connect
watch <id>` follows that one until it ends (ids: `list_sessions`, or the
directories under `state/bridge/sessions/`). It shows the console as SPEARKA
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
`spearka-connect restart`, the watcher shows each turn's request from the
audit instead, and an answer given mid-turn does not appear.

`watch` runs the checkout's own `spearka-chat bridge watch` (`src/client/bridge/bridge_watch.cpp`),
so the checkout's `docker/spearka-connect` has it before any image rebuild:

```sh
docker exec -it <container> /opt/llm/spear/docker/spearka-connect watch
```

The `spearka-connect` installed in the image (`/usr/local/bin`) gains `watch`
at the next image build (`build-tiered.sh code`).

**Statistics on a session.** `spearka-connect stats [ID]` shows one bridge
session, one shot, and exits — `watch` as a summary. From the container,
before the command is wired into the image's `spearka-connect`:

```sh
docker exec -it <container> /opt/llm/spear/bin/spearka-chat bridge stats [SESSION_ID] \
    --state-dir "$SPEARKA_STATE_DIR" --url http://127.0.0.1:8765/mcp
```

(inside the container the program needs no `--state-dir`/`--url`: its
defaults are the image's.) Without an id it shows the newest session still
running, or the newest one at all when none is running; an id names its
session, and an unknown id is an error, not a selection. It is the
checkout's `spearka-chat bridge stats` (`src/client/bridge/bridge_stats.cpp`), and reads
only the bridge's read-only tools (`list_sessions`, `tool_results`) with the
bridge's token from `state/bridge/token` (never printed).

What it shows, and what the record does not keep:

- **state, started, cwd, messages sent** — the bridge's own record of the
  session (`list_sessions`).
- **elapsed** — measured now, from the recorded start, while the session is
  not exited. An exited session keeps no end time, so its elapsed is
  `unavailable`; this is a wall-time span, not a measure of the work.
- **tool calls** — the audit sessions the bridge recorded for that bridge
  session, counted by each call's *recorded* status (the `status` the
  trajectory kept, e.g. `ok`, `error`; a call with no recorded status is
  counted under `no status recorded`). When no audit session is recorded yet
  (the session just started, or the recorder has not written), the count is
  `unavailable`; a recorded audit with no calls says `0 recorded`.

What it never shows, because the record does not keep it: any token usage
and any per-model time. Both would be guesses; the summary labels such
quantities `unavailable` instead of inventing them. `stats` writes nothing:
no file under the state directory and no message to the session.

Testing without OpenAI: `SPEARKA_CONNECT_LOCAL_PROXY=1 spearka-connect` runs
tunnel-client's own local control plane, with no credential, and
`/tmp/spearka-connect/proxy.json` names the MCP URL that reaches the bridge
through it.

## Corpus paths are relative, on purpose

`docker/projects.docker.json` is generated by `build.sh` from this machine's
`projects.json` (in the configuration directory); it is not in the repository,
and a clone without one gets an empty registry. It registers every corpus **relative** to `SPEARKA_CORPUS_ROOT`
(`/corpora` in the image), where the workstation registry uses absolute paths
under `/home/operator`. That is what makes the same image
work for someone whose checkouts live elsewhere. `resolve_corpus_path()` leaves
absolute paths untouched, so the workstation keeps behaving exactly as before.

A tree you do not have is not an error: the entrypoint prints what resolved and
what did not, at startup, rather than letting a missing corpus show up three
questions later as an empty retrieval.

## Privileges and limits are Docker's

```
--cap-drop ALL --security-opt no-new-privileges --user <uid>:<gid>
--memory <M> --memory-swap <M> --pids-limit <N> [--cpus <C>] --network host
```

The harness runs every authorized command directly in the container, as a
child process in its own process group, with the container's rights: no Linux
capability, no privilege gained through a setuid binary, the user's own uid,
one memory bound for the whole container with no escape into swap, a bound on
processes. The ssh key and `known_hosts` are mounted read-only. Nothing
beneath the command confines it further: the container is the boundary.

The launcher reads these knobs from `spearka-private/local.conf`:
`SPEARKA_DOCKER_NETWORK` (default `host`, which the localhost tunnel to the
inference host needs; `none` cuts commands off the network),
`SPEARKA_DOCKER_MEMORY` (default three quarters of the machine),
`SPEARKA_DOCKER_PIDS` (default 4096), `SPEARKA_DOCKER_CPUS` (unset),
`SPEARKA_DOCKER_READ_ONLY` (default 1: a read-only root filesystem, with
executable tmpfs mounts at `/tmp` and `/var/tmp`) and `SPEARKA_DOCKER_ARGS`,
further `docker run` arguments split on blanks (`--ulimit nofile=4096`, a
read-only bind…).

`spearka-chat` run natively, outside a container, runs the same commands with
the user's own rights and no isolation; its banner says so.

## What a command may do

Interpreters, shell scripts and programs by path run like `make`, with the
container's rights. Their `TMPDIR` is a private scratch directory of the
session, removed when it ends; `/tmp` is the container's. Privilege,
deletion, credentials, operator prohibitions and protected targets are still
judged by the policy. In `--auto`, a scope inferred from the request is
reported, not enforced; an explicit grant ("you may modify the related
modules") widens the scope in every mode.

The time budgets are generous by default and set from the environment:
`SPEARKA_TURN_LIVENESS` (900 s without a sign of life),
`SPEARKA_HARNESS_STEP_ALLOWANCE` (300 s), `SPEARKA_MAX_TURN_SECONDS` (14400 s) and
`SPEARKA_STALL_THRESHOLD` (8 actions without progress).

## Refreshing the index

The baked index is a snapshot. To ship a newer one, re-index on the workstation
and rebuild the image — the index (`vector-store/` in the state directory, or
`SPEARKA_INDEX_DIR`) is copied late in the Dockerfile, so only that layer and the
ones after it are rebuilt.

```sh
spearka-chat corpus reindex NAME   # updates ~/.local/state/spearka/vector-store
scripts/docker/build.sh --profile private
```

### Independent retrieval indexes

Project images inherit the base index and registry and add only their
project collections in `knowledge/index/project` (`SPEARKA_PROJECT_DB_PATH`;
the base's is `knowledge/index/base`, `SPEARKA_SHIPPED_DB_PATH`). The runtime searches personal,
project, then base stores, retaining the existing cross-corpus fusion.
The launcher reuses the base's content-keyed volume across project images.
Existing single-store images still work. The selective stager (`spearka-tools stage-index`) copies only the selected
collections of the native vector store, records and graphs as they are,
without recomputing an embedding. Stop index writers before building: an
active writer or a source that changes during the copy is refused. An index
written by the former ChromaDB implementation cannot be staged; rebuild it. Rebuild the project
on an existing base to adopt this layout; code-only publication cannot
change an old content layer.

### Consumer initialization without a SPEARKA checkout

For an existing project, distribute its actual spearka-private directory
together with its matching PROJECT image. The staged resources in an image
are not a lossless archive of the private directory.

For a new project, the REDS BASE image supplies the standalone initializer:

```sh
cd /path/to/new-project
IMAGE=registry.example/spearka:<version>-base
docker pull "$IMAGE"
docker run --rm --user "$(id -u):$(id -g)" \
    -v "$PWD:/project" -w /project \
    --entrypoint /opt/spearka/bootstrap/scripts/spearka-init \
    "$IMAGE" --image "$IMAGE"
. spearka-private/env.sh
spearka
```

The kit is also in PROJECT images, for creating or refreshing launch files
against an explicit image reference. It does not need a Docker socket or
a SPEARKA checkout. The project's `spearka-private/client/knowledge` is read
over the image's knowledge on every request. New corpora can be registered and indexed in the normal way.
The kit and overlay support are in the CODE layer; no content rebuild is
needed to add them to an existing image.
