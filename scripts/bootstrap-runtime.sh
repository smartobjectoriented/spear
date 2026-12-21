#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Reconstruct a SPEARKA runtime directory from a versioned manifest.
#
#     scripts/bootstrap-runtime.sh --root ~/spearka-runtime
#     scripts/bootstrap-runtime.sh --root ~/spearka-runtime --verify
#     scripts/bootstrap-runtime.sh --root ~/spearka-runtime --dry-run
#
# What it builds is a deployable runtime and nothing else:
#
#     <root>/llama.cpp     the pinned revision, built
#     <root>/models/gguf   the served weights
#     <root>/embed         the embedding worker, built, and its launcher
#     <root>/models/embed  the embedding models
#     <root>/config        server.conf and gpu.conf
#     <root>/log           empty, for whatever supervises the server
#
# It does NOT reconstruct migration rollback trees, historical logs or any
# host secret. Those are sediment, not runtime: see "excluded" in the
# manifest. Nothing here touches a vector index, a training tree, or any path
# the manifest does not name.
#
# Every version this installs comes from server/runtime/manifest.json -- an
# immutable llama.cpp commit, exact model shards with their publisher's
# hashes, embedding models at exact revisions. No "latest", no branch name: a moving
# ref would mean the binary serving today differs from the one measured, with
# nothing recording that it changed.
#
# The machine-specific values are arguments, never file contents: --root and
# --gpu (or SPEARKA_GPU_UUID). No host, account, card or path from any real
# deployment appears in this file or in the manifest.
#
# Work is skipped when what is there already satisfies the manifest, so a
# second run neither re-downloads the model nor rebuilds a correct binary. What it
# would do is visible in advance with --dry-run, and checkable afterwards --
# without writing anything -- with --verify.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# The release this is: "[spearka vX.Y.Z] <script> <args>" on stderr, once.
[ -r "$HERE/common/banner.sh" ] && . "$HERE/common/banner.sh"
REPO="$(cd "$HERE/.." && pwd)"
MANIFEST="${SPEARKA_RUNTIME_MANIFEST:-$REPO/server/runtime/manifest.json}"

ROOT="${SPEARKA_RUNTIME_ROOT:-}"
GPU="${SPEARKA_GPU_UUID:-}"
MODE=install
SKIP_MODEL=0 SKIP_LLAMA=0 SKIP_EMBED=0 CHECKSUM=0 PROBE=0

usage() {
    sed -n '2,/^set -euo/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//; $d'
    cat <<'USAGE'
Options:
  --root PATH        where the runtime lives     (or SPEARKA_RUNTIME_ROOT)
  --gpu UUID         card to pin the server to   (or SPEARKA_GPU_UUID)
  --manifest PATH    override the manifest       (or SPEARKA_RUNTIME_MANIFEST)
  --verify           report state, write nothing
  --dry-run          report intent, write nothing
  --checksum         with --verify, hash the model shards (reads the whole model)
  --probe            with --verify, encode through the worker end to end
  --skip-model       leave <root>/models alone
  --skip-llama       leave <root>/llama.cpp alone
  --skip-embed       leave <root>/embed alone
  -h, --help         this text

Exit: 0 all good, 1 work failed, 2 --verify found a problem, 78 misconfigured.
USAGE
}

while [ $# -gt 0 ]; do
    case "$1" in
        --root)     ROOT="${2:-}"; shift 2 ;;
        --gpu)      GPU="${2:-}"; shift 2 ;;
        --manifest) MANIFEST="${2:-}"; shift 2 ;;
        --verify)   MODE=verify; shift ;;
        --dry-run)  MODE=dryrun; shift ;;
        --checksum) CHECKSUM=1; shift ;;
        --probe)    PROBE=1; shift ;;
        --skip-model) SKIP_MODEL=1; shift ;;
        --skip-llama) SKIP_LLAMA=1; shift ;;
        --skip-embed) SKIP_EMBED=1; shift ;;
        -h|--help)  usage; exit 0 ;;
        *) echo "bootstrap-runtime.sh: unknown option: $1" >&2; echo "  --help lists them." >&2; exit 78 ;;
    esac
done

[ -n "$ROOT" ] || { echo "bootstrap-runtime.sh: --root is required (or SPEARKA_RUNTIME_ROOT)." >&2; exit 78; }
[ -r "$MANIFEST" ] || { echo "bootstrap-runtime.sh: no readable manifest: $MANIFEST" >&2; exit 78; }
command -v jq >/dev/null || { echo "bootstrap-runtime.sh: jq is required to read the manifest." >&2; exit 78; }

# Expand ~ and make absolute without requiring the directory to exist yet.
case "$ROOT" in "~") ROOT="$HOME" ;; "~/"*) ROOT="$HOME/${ROOT#\~/}" ;; esac
case "$ROOT" in /*) ;; *) ROOT="$PWD/$ROOT" ;; esac

# ── manifest access ──────────────────────────────────────────────────
# One reader. Every value below comes from the manifest through it, so a
# profile change is a manifest edit and never a script edit.
#
# A dotted key; a numeric component indexes a list. A list prints one element
# per line. A key the manifest lacks is an error, never an empty value.

m() { jq -r --arg k "$1" '
    getpath($k | split(".") | map(tonumber? // .)) as $v
    | if $v == null then error("the manifest has no \($k)")
      elif ($v | type) == "array" then $v | map(tostring) | join("\n")
      else $v | tostring end' "$MANIFEST"; }

MANIFEST_VERSION=$(m spearka_runtime_manifest)
[ "$MANIFEST_VERSION" = "1" ] || {
    echo "bootstrap-runtime.sh: manifest version $MANIFEST_VERSION, this script speaks 1." >&2
    exit 78
}

PROFILE=$(m profile.name)
LLAMA_REPO=$(m llama_cpp.repository)
LLAMA_REV=$(m llama_cpp.revision)
LLAMA_BUILD=$(m llama_cpp.build_number)
LLAMA_BIN_REL=$(m llama_cpp.binary)
CUDA_ARCH="${SPEARKA_SERVER_CUDA_ARCH:-$(m llama_cpp.cuda_architecture)}"
MODEL_REPO=$(m model.repository)
MODEL_DIR=$(m model.directory)
MODEL_REV=$(m model.revision)
MODEL_FIRST=$(m model.first_shard)
EMBED_PROTOCOL=$(m embedding.protocol_version)
EMBED_MODEL=$(m embedding.probe.model)
EMBED_DIM=$(m embedding.probe.dimension)
EMBED_WORKER=$(m embedding.worker)
EMBED_HEADER="$REPO/$(m embedding.protocol_header)"

LLAMA_SRC="$ROOT/llama.cpp"
LLAMA_BIN="$LLAMA_SRC/$LLAMA_BIN_REL"
MODELS="$ROOT/models/gguf"
EMBED_BUILD="$ROOT/$(m embedding.build)"
EMBED_BIN="$ROOT/$(m embedding.bin)"
EMBED_MODELS="$ROOT/$(m embedding.models_directory)"
CONF="$ROOT/config/server.conf"
GPU_CONF="$ROOT/config/gpu.conf"

# ── scratch ──────────────────────────────────────────────────────────
# One trap. Bash keeps a single EXIT handler, so a second `trap ... EXIT`
# replaces the first rather than adding to it -- and whatever the first one
# was cleaning up then leaks.
SCRATCH=()
cleanup() { [ "${#SCRATCH[@]}" -gt 0 ] && rm -rf -- "${SCRATCH[@]}"; return 0; }
trap cleanup EXIT

# ── reporting ────────────────────────────────────────────────────────
problems=0
bold() { printf '\n\033[1m== %s\033[0m\n' "$1"; }
ok()   { printf '  \033[32mok\033[0m      %s\n' "$1"; }
info() { printf '  ..      %s\n' "$1"; }
plan() { printf '  \033[36mwould\033[0m   %s\n' "$1"; }
keep() { printf '  \033[32mreuse\033[0m   %s\n' "$1"; }
bad()  { printf '  \033[31mMISSING\033[0m %s\n' "$1"; problems=$((problems + 1)); }

writing() { [ "$MODE" = install ]; }

# ── layout ───────────────────────────────────────────────────────────
bold "layout  ($ROOT)"
info "profile $PROFILE, manifest version $MANIFEST_VERSION"
while read -r d; do
    [ -n "$d" ] || continue
    if [ -d "$ROOT/$d" ]; then ok "$d/"
    elif writing; then mkdir -p "$ROOT/$d"; ok "$d/  (created)"
    elif [ "$MODE" = dryrun ]; then plan "create $d/"
    else bad "$d/"
    fi
done < <(m layout.directories)

# ── llama.cpp ────────────────────────────────────────────────────────
llama_state() {
    [ -d "$LLAMA_SRC/.git" ] || { echo absent; return; }
    local have
    have=$(git -C "$LLAMA_SRC" rev-parse HEAD 2>/dev/null || echo none)
    [ "$have" = "$LLAMA_REV" ] || { echo wrong-revision; return; }
    [ -x "$LLAMA_BIN" ] || { echo unbuilt; return; }
    # The binary reports the commit it was built from, which is the only
    # evidence that the checkout was not moved after the build.
    if LD_LIBRARY_PATH="$(dirname "$LLAMA_BIN")" "$LLAMA_BIN" --version 2>&1 |
         grep -q "build $LLAMA_BUILD"; then echo current; else echo stale-build; fi
}

bold "llama.cpp"
if [ "$SKIP_LLAMA" = 1 ]; then
    info "skipped (--skip-llama)"
else
    state=$(llama_state)
    info "pinned to ${LLAMA_REV:0:12} (build $LLAMA_BUILD), arch $CUDA_ARCH"
    case "$MODE:$state" in
        *:current)      keep "built and current: $LLAMA_BIN" ;;
        verify:absent)  bad "no checkout at $LLAMA_SRC" ;;
        verify:*)       bad "$state: $LLAMA_SRC" ;;
        dryrun:absent)  plan "clone $LLAMA_REPO at ${LLAMA_REV:0:12} and build llama-server" ;;
        dryrun:*)       plan "$state -> fetch ${LLAMA_REV:0:12} and rebuild llama-server" ;;
        install:*)
            [ -d "$LLAMA_SRC/.git" ] || git clone -q "$LLAMA_REPO" "$LLAMA_SRC"
            git -C "$LLAMA_SRC" fetch -q origin "$LLAMA_REV" 2>/dev/null ||
                git -C "$LLAMA_SRC" fetch -q --tags origin
            git -C "$LLAMA_SRC" checkout -q --detach "$LLAMA_REV"
            info "checked out ${LLAMA_REV:0:12} (detached: a branch would move)"
            # Delegate the build. install-llamacpp.sh already picks a CUDA
            # compiler new enough for the architecture and derives the build
            # tree from the binary path; duplicating that here would be a
            # second implementation to keep in step.
            SPEARKA_SERVER_LLAMA_BIN="$LLAMA_BIN" \
            SPEARKA_SERVER_CUDA_ARCH="$CUDA_ARCH" \
                "$REPO/server/inference/install-llamacpp.sh" --no-model
            [ -x "$LLAMA_BIN" ] || { echo "  build produced no $LLAMA_BIN" >&2; exit 1; }
            ok "built $LLAMA_BIN"
            ;;
    esac
fi

# ── model ────────────────────────────────────────────────────────────
shard_names() {
    jq -r '.model.shards[] | "\(.name) \(.size) \(.sha256)"' "$MANIFEST"; }

bold "model"
if [ "$SKIP_MODEL" = 1 ]; then
    info "skipped (--skip-model)"
else
    info "$MODEL_REPO  ($(m model.quantisation), $(m model.total_bytes) bytes)"
    missing=0
    while read -r name size sha; do
        [ -n "$name" ] || continue
        f="$MODELS/$name"
        if [ ! -f "$f" ]; then
            missing=$((missing + 1))
            case "$MODE" in
                verify) bad "$name  absent" ;;
                dryrun) plan "download $name ($size bytes)" ;;
                *)      info "$name  absent -> will fetch" ;;
            esac
            continue
        fi
        actual=$(stat -c %s "$f")
        if [ "$actual" != "$size" ]; then
            missing=$((missing + 1))
            case "$MODE" in
                verify) bad "$name  $actual bytes, manifest says $size" ;;
                dryrun) plan "re-download $name (has $actual, wants $size)" ;;
                *)      info "$name  wrong size -> will refetch" ;;
            esac
            continue
        fi
        if [ "$CHECKSUM" = 1 ] && [ "$MODE" = verify ]; then
            got=$(sha256sum "$f" | cut -d' ' -f1)
            if [ "$got" = "$sha" ]; then ok "$name  size and sha256"
            else bad "$name  sha256 $got, manifest says $sha"; fi
        else
            keep "$name  $size bytes"
        fi
    done < <(shard_names)

    if [ "$missing" -gt 0 ] && [ "$MODE" = install ]; then
        # One implementation of "download a sharded GGUF". Naming any member
        # fetches the set, and -c resumes rather than restarting.
        SPEARKA_SERVER_MODEL_REPO="$MODEL_REPO" \
        SPEARKA_SERVER_MODEL_REVISION="${MODEL_REV:-main}" \
        SPEARKA_SERVER_MODEL_FILE="${MODEL_DIR:+$MODEL_DIR/}$MODEL_FIRST" \
        SPEARKA_SERVER_MODELS_DIR="$MODELS" \
            "$REPO/server/scripts/fetch-model.sh"
        ok "fetched $missing shard(s)"
    elif [ "$missing" -eq 0 ]; then
        info "all shards present -- nothing to download"
    fi
fi

# ── embedding runtime ────────────────────────────────────────────────
embed_state() {
    [ -x "$EMBED_BIN/$EMBED_WORKER" ] || { echo absent; return; }

    # The worker speaks the protocol of the checkout it was built from: the
    # header's version must be the manifest's.

    grep -Eq "^#define EMBED_PROTOCOL_VERSION $EMBED_PROTOCOL\$" "$EMBED_HEADER" 2>/dev/null ||
        { echo broken; return; }

    local name file size
    while read -r name file size; do
        [ "$(stat -c %s "$EMBED_MODELS/$file" 2>/dev/null)" = "$size" ] || { echo models-missing; return; }
    done < <(jq -r '.embedding as $e | $e.models[] | select(.name as $n | $e.default_models | index($n))
                    | "\(.name) \(.file) \(.size)"' "$MANIFEST")
    echo ready
}

bold "embedding runtime"
if [ "$SKIP_EMBED" = 1 ]; then
    info "skipped (--skip-embed)"
else
    info "protocol v$EMBED_PROTOCOL, probe $EMBED_MODEL -> $EMBED_DIM dimensions"
    state=$(embed_state)
    case "$MODE:$state" in
        *:ready)       keep "worker and models satisfy the manifest: $EMBED_BIN" ;;
        verify:absent) bad "no $EMBED_WORKER in $EMBED_BIN" ;;
        verify:broken) bad "worker incomplete or built for another protocol: $EMBED_BIN" ;;
        verify:models-missing) bad "embedding models missing or wrong size in $EMBED_MODELS" ;;
        dryrun:absent) plan "build $EMBED_WORKER from $REPO into $EMBED_BIN and fetch the embedding models" ;;
        dryrun:*)      plan "$state -> rebuild $EMBED_BIN and fetch into $EMBED_MODELS" ;;
        install:*)
            # The worker comes from this checkout, built apart
            # from any build of the developer's own.

            missing=()
            for lib in libcurl libpcre2-8 sqlite3 libxml-2.0 openssl bdw-gc; do
                pkg-config --exists "$lib" 2>/dev/null || missing+=("$lib")
            done
            [ "${#missing[@]}" -eq 0 ] || {
                echo "  missing to build the worker: ${missing[*]}" >&2
                echo "  sudo apt-get install pkg-config libcurl4-openssl-dev libpcre2-dev libsqlite3-dev libxml2-dev libssl-dev libgc-dev" >&2
                exit 1
            }

            cmake -S "$REPO" -B "$EMBED_BUILD" -DCMAKE_BUILD_TYPE=Release \
                -DSPEARKA_BUILD_TESTS=OFF -DSPEARKA_WERROR=OFF \
                -DSPEARKA_BIN_DIR="$EMBED_BUILD/bin" >/dev/null
            cmake --build "$EMBED_BUILD" -j"$(nproc)" --target "$EMBED_WORKER" >/dev/null
            install -D -m 0755 "$EMBED_BUILD/bin/$EMBED_WORKER" "$EMBED_BIN/$EMBED_WORKER"
            "$REPO/server/scripts/fetch-embed-models.sh" --manifest "$MANIFEST" "$EMBED_MODELS" >/dev/null
            [ "$(embed_state)" = ready ] || { echo "  embedding runtime still does not satisfy the manifest" >&2; exit 1; }
            ok "built $EMBED_BIN, models in $EMBED_MODELS"
            ;;
    esac

    # The launcher pins the card on the machine that owns it, so the client's
    # command names this wrapper and nothing about the GPU reaches the client.
    # One written for another worker is replaced.

    LAUNCH="$ROOT/$(m embedding.launcher)"
    if [ -x "$LAUNCH" ] && grep -q 'SPEARKA_GPU_UUID' "$LAUNCH" 2>/dev/null &&
       grep -q "$EMBED_WORKER" "$LAUNCH" 2>/dev/null; then
        keep "launcher $LAUNCH"
    elif writing; then
        sed "s|@LLAMA_BIN_REL@|$LLAMA_BIN_REL|; s|@WORKER@|$EMBED_WORKER|; s|@REPO@|$REPO|" > "$LAUNCH" <<'LAUNCHER'
#!/bin/bash
# The embedding worker, as this machine runs it.
#
# The card is a property of THIS host, not of the client: on a shared machine
# the other cards are somebody else's, and taking the first visible one is how
# an encoding ends in "CUDA out of memory" against a card that is already
# full. So the client's command names this wrapper, and the UUID stays here,
# beside the machine it describes.
#
# A UUID and not an index: an index changes across reboots and with
# enumeration order, and nvidia-smi and CUDA disagree about it on some hosts.
#
# The worker relays to this host's embedding endpoint: SPEARKA_EMBED_URL when
# set, else the runtime's llama-server, started here on the pinned card with
# the runtime's models.
#
# Generated by scripts/bootstrap-runtime.sh. Edit freely -- the bootstrap
# leaves an existing launcher alone.

set -e
RT="$(cd "$(dirname "$0")" && pwd)"
if [ -r "$RT/gpu.conf" ]; then
    export SPEARKA_GPU_UUID="$(sed -n '1p' "$RT/gpu.conf")"
    export CUDA_VISIBLE_DEVICES="$SPEARKA_GPU_UUID"
fi
if [ -z "${SPEARKA_EMBED_URL:-}" ]; then
    SPEARKA_EMBED_URL="$(SPEARKA_EMBED_LLAMA_BIN="$RT/../llama.cpp/@LLAMA_BIN_REL@" \
        SPEARKA_EMBED_MODELS_DIR="$RT/../models/embed" SPEARKA_EMBED_RUN_DIR="$RT/run" \
        "${SPEARKA_CHECKOUT:-@REPO@}/server/scripts/serve-embed.sh" --detach)"
    export SPEARKA_EMBED_URL
fi
exec "$RT/bin/@WORKER@"
LAUNCHER
        chmod +x "$LAUNCH"
        ok "wrote $LAUNCH"
        if [ -n "$GPU" ]; then printf '%s\n' "$GPU" > "$ROOT/embed/gpu.conf"; ok "pinned embed card"; fi
    elif [ "$MODE" = dryrun ]; then plan "write $LAUNCH"
    else bad "no launcher at $LAUNCH"
    fi

    # An end-to-end probe: the real launcher, the real protocol, one short
    # text, and the dimension the profile says the answer must have. Opt-in,
    # because it loads the model -- which on a cold cache is a download.
    #
    # The state check proves the files; only this proves the worker.
    #
    # The request is the one a client sends (src/include/common/sp_embed_protocol.h);
    # the first line of the answer is its header: the dimension, or the error.
    if [ "$PROBE" = 1 ] && [ "$MODE" = verify ] && [ -x "$LAUNCH" ]; then
        probe_err=$(mktemp); SCRATCH+=("$probe_err")
        header=$(jq -nc --arg model "$EMBED_MODEL" --argjson version "$EMBED_PROTOCOL" \
                     '{spearka_embed_protocol: $version, model: $model, texts: ["a short probe"],
                       prefix: "", max_seq_length: 1024, normalize: true, batch_size: 1,
                       trust_remote_code: false}' |
                 timeout 900 "$LAUNCH" 2>"$probe_err" | head -n 1) || true
        probe_out=$(jq -r 'if .status == "ok" then "dim \(.dim) count \(.count)"
                           else "\(.kind): \(.error)" end' <<<"$header" 2>/dev/null) || true
        [ -n "$probe_out" ] || probe_out=$(tail -c 200 "$probe_err" | tr '\n' ' ')
        case "$probe_out" in
            "dim $EMBED_DIM count 1")
                ok "worker probe: $EMBED_MODEL -> $EMBED_DIM dimensions" ;;
            "dim "*)
                bad "worker probe returned '$probe_out', profile says dim $EMBED_DIM" ;;
            *)  bad "worker probe failed: ${probe_out:-no answer}" ;;
        esac
    elif [ "$PROBE" = 1 ] && [ "$MODE" != verify ]; then
        info "--probe applies to --verify only"
    fi
fi

# ── configuration ────────────────────────────────────────────────────
bold "configuration"
if [ -f "$CONF" ]; then
    keep "$CONF  (left alone: it is this deployment's, not the manifest's)"
elif writing; then
    {
        echo "# Generated by scripts/bootstrap-runtime.sh from manifest profile"
        echo "# '$PROFILE'. Every value below is a default from the manifest;"
        echo "# edit freely -- a later bootstrap will not overwrite this file."
        echo
        echo "SPEARKA_SERVER_LLAMA_BIN=$LLAMA_BIN"
        echo "SPEARKA_SERVER_MODEL=$MODELS/$MODEL_FIRST"
        echo
        jq -r '.server_defaults | to_entries[] | "\(.key)=\(.value)"' "$MANIFEST"
        echo
        echo "# The model card's flags (the manifest's model_flags)."
        echo "SPEARKA_SERVER_MODEL_ARGS=\"$(jq -r '.model_flags.flags | join(" ")' "$MANIFEST")\""
    } > "$CONF"
    ok "wrote $CONF"
elif [ "$MODE" = dryrun ]; then plan "write $CONF from the manifest defaults"
else bad "no $CONF"
fi

if [ -f "$GPU_CONF" ]; then
    keep "$GPU_CONF"
elif [ -n "$GPU" ] && writing; then
    {
        echo "# Which GPU this deployment may use. Supplied to the bootstrap as"
        echo "# --gpu / SPEARKA_GPU_UUID: it names one machine's allocation and so"
        echo "# is never carried in the public manifest."
        echo "SPEARKA_SERVER_GPU_UUID=$GPU"
    } > "$GPU_CONF"
    ok "wrote $GPU_CONF"
elif [ -n "$GPU" ] && [ "$MODE" = dryrun ]; then plan "write $GPU_CONF"
elif [ "$MODE" = verify ]; then
    info "$GPU_CONF absent -- unpinned. Correct on a single-GPU host, risky on a shared one."
else
    info "no --gpu given; leaving the server unpinned (see server/config/gpu.conf.example)"
fi

# ── serving semantics ────────────────────────────────────────────────
# Compare a launcher command line, one argument per line, with the profile: a
# fixed flag missing or different is a problem; a default the deployment
# changed is only said. An option followed by a non-option takes it as its
# value; one followed by another option or by nothing is a switch.

check_serving() {
    local -a argv
    local -A pairs=()
    local i=0 n a flag name value got want key fails=0

    mapfile -t argv < <(printf '%s\n' "$1" | grep -v '^$')
    n=${#argv[@]}
    while [ "$i" -lt "$n" ]; do
        a=${argv[i]}
        if [[ $a == --* ]]; then
            if [ $((i + 1)) -lt "$n" ] && [[ ${argv[i + 1]} != --* ]]; then
                pairs[$a]=${argv[i + 1]}; i=$((i + 2))
            else
                pairs[$a]=$'\001'; i=$((i + 1))
            fi
        else
            i=$((i + 1))
        fi
    done

    # How the report names a value: None when absent, True for a switch,
    # the value (quoted with $2) otherwise.

    shown() {
        if [ -z "${pairs[$1]+set}" ]; then echo None
        elif [ "${pairs[$1]}" = $'\001' ]; then echo True
        else echo "${2:-}${pairs[$1]}${2:-}"
        fi
    }

    while IFS= read -r flag; do
        name=${flag%% *}
        value=
        [[ $flag == *" "* ]] && value=${flag#* }
        if { [ -z "$value" ] && [ "${pairs[$name]-}" = $'\001' ]; } ||
           { [ -n "$value" ] && [ "$(shown "$name")" = "$value" ]; }; then
            printf '  \033[32mok\033[0m      launcher emits %s\n' "$flag"
        else
            printf "  \033[31mMISSING\033[0m launcher emits %s=%s, profile says '%s'\n" \
                "$name" "$(shown "$name" "'")" "$flag"
            fails=$((fails + 1))
        fi
    done < <(jq -r '.server_fixed_flags.flags[], .model_flags.flags[]' "$MANIFEST")

    for key in SPEARKA_SERVER_CTX:--ctx-size SPEARKA_SERVER_PARALLEL:--parallel \
               SPEARKA_SERVER_NGL:--n-gpu-layers SPEARKA_SERVER_PORT:--port \
               SPEARKA_SERVER_HOST:--host SPEARKA_SERVER_THREADS:--threads; do
        flag=${key#*:}
        want=$(jq -r --arg k "${key%%:*}" '.server_defaults[$k] // empty | tostring' "$MANIFEST")
        [ -n "$want" ] || continue
        got=$(shown "$flag")
        if [ "$got" = "$want" ]; then
            printf '  \033[32mok\033[0m      %s %s\n' "$flag" "$want"
        else
            # A deployment may legitimately differ from the profile default.

            printf "  ..      %s %s -- profile default is %s (this deployment's choice)\n" "$flag" "$got" "$want"
        fi
    done
    [ "$fails" -eq 0 ]
}

# Not a reimplementation of the launcher: run the real serve.sh against a stub
# binary that prints its own argv, so precedence, the MoE guess and the fixed
# flags are exercised rather than assumed.
if [ "$MODE" = verify ] && [ -f "$CONF" ]; then
    bold "serving semantics"
    # Not a reimplementation of the launcher: run the real serve.sh against a
    # stub binary that prints its own argv, so precedence, the MoE guess and
    # the fixed flags are exercised rather than assumed.
    #
    # serve.sh refuses to run without a READABLE model, and rightly so. Verify
    # must work on a runtime whose weights are absent or skipped, so it stands
    # in a stub file carrying the real basename -- the name is what the MoE
    # guess reads, so the substitution changes nothing the check is about.
    STUBDIR=$(mktemp -d); SCRATCH+=("$STUBDIR")
    printf '#!/bin/bash\nprintf "%%s\\n" "$@"\n' > "$STUBDIR/llama-server"
    chmod +x "$STUBDIR/llama-server"
    stub_model="$MODELS/$MODEL_FIRST"
    [ -r "$stub_model" ] || { : > "$STUBDIR/$MODEL_FIRST"; stub_model="$STUBDIR/$MODEL_FIRST"; }

    argv=$(SPEARKA_SERVER_ROOT="$ROOT" \
           SPEARKA_SERVER_LLAMA_BIN="$STUBDIR/llama-server" \
           SPEARKA_SERVER_MODEL="$stub_model" \
           bash "$REPO/server/inference/serve.sh" 2>/dev/null) || argv=""

    if [ -z "$argv" ]; then
        # Never read an empty result as "every flag is missing": that reports
        # a launcher failure as a configuration failure, and names the wrong
        # thing to go and fix.
        bad "serve.sh produced no command line -- cannot check serving semantics"
        SPEARKA_SERVER_ROOT="$ROOT" SPEARKA_SERVER_LLAMA_BIN="$STUBDIR/llama-server" \
        SPEARKA_SERVER_MODEL="$stub_model" \
            bash "$REPO/server/inference/serve.sh" 2>&1 >/dev/null | sed 's/^/          /' | head -5
    else
        check_serving "$argv" || problems=$((problems + 1))
    fi
fi

# ── result ───────────────────────────────────────────────────────────
echo
case "$MODE" in
    verify)
        if [ "$problems" -eq 0 ]; then echo "runtime at $ROOT satisfies the manifest."; exit 0
        else echo "runtime at $ROOT: $problems problem(s)." >&2; exit 2; fi ;;
    dryrun) echo "dry run: nothing was created, downloaded, built or removed." ;;
    *)      echo "runtime ready at $ROOT"
            echo "  serve with: server/inference/serve.sh   (SPEARKA_SERVER_ROOT=$ROOT)" ;;
esac
