#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Snapshot the SO3 cross-toolchain headers into a stable corpus root.
#
# The toolchain lives under build/tmp/, which the build system deletes and
# rebuilds: a corpus pointing straight at it goes empty without warning, and
# its index silently answers nothing. The header set is an API surface that
# only changes with the toolchain version, so a copy is the honest form.
#
# Re-run after a toolchain rebuild, then reindex the corpus:
#   refresh-musl-headers.sh
#   spearka-chat corpus reindex musl-headers
#
#   refresh-musl-headers.sh [toolchain-include-dir] [destination]
#
# The destination defaults to the path the corpus registry gives musl-headers,
# so the snapshot lands where the index reads it. SPEARKA_MUSL_HEADERS_DIR sets
# it too, for when the caller is a cron line rather than a person.
set -euo pipefail

SRC="${1:-$HOME/sye/sye_sol/build/tmp/toolchains/arm-linux-musleabihf/arm-linux-musleabihf/include}"
REGISTRY="${SPEARKA_CONFIG_DIR:-${SPEAR_CONFIG_DIR:-$(d="${XDG_CONFIG_HOME:-$HOME/.config}"; [ ! -e "$d/spearka" ] && [ -d "$d/spear" ] && echo "$d/spear" || echo "$d/spearka")}}/projects.json"
DST="${2:-${SPEARKA_MUSL_HEADERS_DIR:-$(jq -r '.["musl-headers"].path // empty' "$REGISTRY" 2>/dev/null)}}"

# `--where` prints the destination and exits.
if [ "${1:-}" = "--where" ]; then echo "$DST"; exit 0; fi

[ -n "$DST" ] || { echo "no destination: musl-headers is not registered; pass one" >&2; exit 1; }

[ -d "$SRC" ] || { echo "toolchain headers not found: $SRC" >&2; exit 1; }

# c++/ is libstdc++ (14 MB) and linux/ is kernel UAPI (6 MB): neither is the C
# library an SO3 application links against.
rsync -a --delete \
  --exclude 'c++/' --exclude 'linux/' --exclude 'xen/' --exclude 'drm/' \
  --exclude 'mtd/' --exclude 'scsi/' --exclude 'rdma/' --exclude 'sound/' \
  --exclude 'video/' --exclude 'asm/' --exclude 'asm-generic/' \
  "$SRC/" "$DST/"

echo "$(find "$DST" -name '*.h' | wc -l) headers in $DST"
