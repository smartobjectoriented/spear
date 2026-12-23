# SPEARKA harness, self-contained enough to hand to a colleague.
#
# The embedder (bge-m3, 1.2 GB as GGUF) is always baked in, with the
# llama-server that serves it. The vector index is baked in WHEN THE BUILDING
# HOST HAS ONE: retrieval then works the moment the
# container starts, with no re-indexing -- which takes hours and needs every
# corpus tree present. The index is built on the host and is not in the
# repository, so a clean clone produces an image that starts and answers, with
# retrieval empty until `spearka-chat corpus index-dir` fills it. Only the source trees are
# mounted, because they are the user's own working copies and change daily.
#
# Corpora are addressed RELATIVE to SPEARKA_CORPUS_ROOT (see projects.docker.json)
# so this image works for someone whose checkouts are not under /home/operator.
#
# Build: scripts/docker/build.sh -- the contexts are not the obvious ones, see there.
#     scripts/docker/build.sh                 # from anywhere; wraps both contexts
# Run:
#     scripts/docker/spearka-docker.sh            # see that script for the flags and why

# The harness's programs, compiled from the repository (the `repo` context).
# Only bin/ leaves this stage: the compilers and the -dev packages stay behind.

FROM ubuntu:24.04 AS build

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake pkg-config ca-certificates \
        libcurl4-openssl-dev libpcre2-dev libsqlite3-dev libxml2-dev \
        libssl-dev libgc-dev \
    && rm -rf /var/lib/apt/lists/*

COPY --from=repo CMakeLists.txt /src/
COPY --from=repo cmake/ /src/cmake/
COPY --from=repo src/ /src/src/
RUN cmake -S /src -B /build -DCMAKE_BUILD_TYPE=Release \
        -DSPEARKA_BUILD_TESTS=OFF -DSPEARKA_WERROR=OFF \
    && cmake --build /build -j"$(nproc)" \
    && mkdir -p /out/opt/spearka \
    && cp -a /src/bin /out/opt/spearka/bin

# llama-server, from the llama.cpp revision the runtime manifest pins. CPU
# only, for any CPU of the architecture: the index ships prebuilt, so the
# only embedding this container ever does is one query at a time.

FROM ubuntu:24.04 AS llama-build

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake git ca-certificates jq \
    && rm -rf /var/lib/apt/lists/*

COPY --from=repo server/runtime/manifest.json /src/server/runtime/manifest.json
COPY --from=repo server/scripts/build-llama.sh /src/server/scripts/build-llama.sh
RUN SPEARKA_LLAMA_NATIVE=0 /src/server/scripts/build-llama.sh /llama.cpp --cpu \
    && install -D -m 0755 /llama.cpp/build/bin/llama-server /out/opt/spearka/llama/llama-server

# The embedding models, downloaded at BUILD time as GGUF files. Left to first
# run they would be a surprise on a machine that may have no Hub access at
# all. bge-m3 embeds the corpora; the vector store's default model is what
# the skill library and the conversation archive use.

FROM ubuntu:24.04 AS embed-fetch

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates wget jq \
    && rm -rf /var/lib/apt/lists/*

COPY --from=repo server/runtime/manifest.json /src/server/runtime/manifest.json
COPY --from=repo server/scripts/fetch-model.sh server/scripts/fetch-embed-models.sh /src/server/scripts/
RUN /src/server/scripts/fetch-embed-models.sh /out/opt/spearka/models \
    && chmod -R a+rX /out/opt/spearka/models

FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
# The first line is the shared libraries the harness's programs link.
# pdftotext reads PDF documents, jq the scripts' JSON. The build tools are
# there because a command of the model is often `make` -- the model must be
# able to test what it wrote.
#
# The second block is bitbake's host prerequisites, taken from ib.md's list,
# python3 and its modules included: they serve the user's builds, not SPEARKA.
# The last block serves the simulators those builds are run in: the libraries
# a QEMU built on the host links, and the programs around it.
#
# They are not optional either: without a generated en_US.UTF-8 bitbake
# refuses to start, and the message blames the host rather than the image.
RUN apt-get update && apt-get install -y --no-install-recommends \
        libcurl4t64 libpcre2-8-0 libsqlite3-0 libxml2 libssl3t64 libgc1 libgomp1 \
        poppler-utils jq ca-certificates curl git openssh-client \
        build-essential cmake ninja-build pkg-config \
        ripgrep less file \
        locales \
        gawk diffstat chrpath socat zstd lz4 texinfo \
        python3 python3-pexpect python3-git python3-jinja2 \
        bison flex bc cpio unzip rsync device-tree-compiler u-boot-tools \
        bubblewrap mtools procps python3-pyelftools \
        libepoxy0 libsdl2-2.0-0 libglib2.0-0t64 libbpf1 libgbm1 libgtk-3-0t64 \
        libasound2t64 libpulse0 libsndio7.0 \
    && sed -i "s/^# *en_US.UTF-8/en_US.UTF-8/" /etc/locale.gen \
    && locale-gen en_US.UTF-8 \
    && rm -rf /var/lib/apt/lists/*

ARG APP=/opt/spearka/client
WORKDIR $APP

# llama-server and the models first: they change far less often than the
# harness code, so an edit to the harness must not refetch 1.2 GB.
COPY --from=llama-build /out/ /
COPY --from=embed-fetch /out/ /
ENV SPEARKA_EMBED_LLAMA_BIN=/opt/spearka/llama/llama-server
ENV SPEARKA_EMBED_MODELS_DIR=/opt/spearka/models

# The prebuilt index, then the code: the programs, and the data files they
# read beside them.
# --chmod on the COPY itself, not a later RUN: a separate chmod would rewrite
# every file into a second 4.2 GB layer. The store opens its sqlite files
# read-write even to query them (WAL), so an index owned by root is unusable
# the moment the container runs as the host user -- which it must, or every
# file it leaves on a mounted volume is root-owned. Its directory keeps the
# name the harness looks for.
COPY --chmod=0777 --from=index . $APP/vector-store/
COPY --from=build /out/ /
COPY *.md $APP/
COPY agent/ $APP/agent/
# The knowledge is CONTENT, staged by build.sh from the checkout's
# client/knowledge: what git tracks of it for a public image, what the baked
# corpora admit for a reds one, all of it for a private one.
COPY --from=knowledge . $APP/knowledge/
COPY eval/ $APP/eval/
COPY deploy/ $APP/deploy/
COPY --from=repo docker/projects.docker.json $APP/projects.json

# The cross-cutting parts of the spearka repo, baked so the image is useful to
# someone who has not cloned it: the shared notes corpus, and `corpora/`, which
# holds the API references. They come from NAMED BUILD CONTEXTS rather than the
# main one, which keeps the build context at client/ and therefore keeps the
# expensive layers above cached.
#
# The notes corpus is a deployment's own writing and is not in this repository;
# `notes` is empty unless build.sh found one, and the corpus is then simply
# absent from the image.
#
# Deliberately NOT baked: llama.cpp-next and src -- gigabytes
# of build artefacts whose retrieval value is small -- and models/
# and the served GGUFs, which are weights, not corpus.
#
# A bind mount on /corpora/spear shadows all of this, which is the intended
# behaviour: someone who HAS the repo works from their own copy.
COPY --from=notes . /corpora/spear/claude/

# The trees a build chose to bake, at the paths the generated registry already
# resolves them to. Empty unless --bake named some, and shadowed by a bind
# mount on /corpora, so a workstation keeps working from its own checkouts.
# This exists for the container that is handed over with nothing mounted,
# where an empty /corpora is not a stale corpus but no corpus at all.
COPY --from=baked --chmod=0777 . /corpora/

# THE COMMON STATE: what the image gives everyone who runs it, read under each
# user's own state and never written. The normative store, so that a harness
# that can bind a standard has one to bind (which documents travel is decided
# per document -- see spearka-tools stage-standards), and the workspace
# knowledge the build was asked to ship (spearka-tools stage-knowledge).
COPY --from=common . /opt/spearka/common/

# The launcher for a machine that has this image and nothing else: a recipient
# copies it out (`docker run --rm --entrypoint cat <image> /opt/spearka/spearka`)
# and runs the image with it, tunnel included.
COPY --from=repo scripts/docker/spearka /opt/spearka/spearka
# The embedding endpoint's launcher and the manifest naming its models.
COPY --chmod=0755 --from=repo server/scripts/serve-embed.sh /opt/spearka/server/scripts/serve-embed.sh
COPY --from=repo server/runtime/manifest.json /opt/spearka/server/runtime/manifest.json
ENV SPEARKA_COMMON_STATE_DIR=/opt/spearka/common
# The standards store stays writable, so that a standard ingested in the
# container can be bound there; it is kept apart from the state directory
# because every documented run mounts its own state over that one.
COPY --from=standards --chmod=0777 . /opt/spearka/common/standards/
ENV SPEARKA_STANDARDS_ROOT=/opt/spearka/common/standards

# The user's own state, for a run that mounts none. 0777 because the session
# WRITES here: history, knowledge, the audit trail, and the container runs as
# whichever uid the operator passes.
RUN mkdir -p /opt/spearka/state && chmod 0777 /opt/spearka/state
ENV SPEARKA_STATE_DIR=/opt/spearka/state
# NOT in /usr/local/bin: the host's copy of that directory is mounted over
# it (189 toolchain symlinks that ib.md tells the operator to put there),
# which would hide the entrypoint and stop the container dead.
COPY --from=repo docker/entrypoint.sh /opt/spearka/entrypoint.sh
COPY --from=repo docker/project-content.sh docker/embed-endpoint.sh docker/image-index.sh /opt/spearka/
RUN chmod +x /opt/spearka/entrypoint.sh

# Where the mounted trees live. Every corpus path in projects.json is relative
# to this, which is the whole point: the colleague mounts THEIR checkouts here.
ENV SPEARKA_CORPUS_ROOT=/corpora
# Where the programs are and the tree whose data files they read: the image's
# layout, not the build stage's.
ENV SPEARKA_ROOT=/opt/spearka
ENV SPEARKA_APP_DIR=$APP
# The image's registry, active-*.conf and index are in $APP, beside its
# content, not in the configuration and state directories.

ENV SPEARKA_CONFIG_DIR=$APP
ENV SPEARKA_DB_PATH=$APP/vector-store
ENV SPEARKA_BIN_DIR=/opt/spearka/bin
# After the system directories: the spearka-chat of /usr/local/bin starts a
# session through the entrypoint, the program of the same name does not.
ENV PATH=$PATH:/opt/spearka/bin
WORKDIR /corpora
ENTRYPOINT ["/opt/spearka/entrypoint.sh"]
