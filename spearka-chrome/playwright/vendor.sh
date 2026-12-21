#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Import the pinned Playwright build sources into the browser block.
# Maintainers run this once, review and commit the tree. Never run at launch.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
revision=3c14ce782706e0a5c474a7034e5eafbd4fe0b7a4
dest="$(cd "$here/../.." && pwd)/src/client/browser/playwright"

# Keep all npm workspaces, build tooling, lockfiles and API documentation
# used by type generation. Omit test suites, browser-engine patch sources,
# examples, CI configuration and user-guide media. The build-time SPEARKA
# patch removes the otherwise unnecessary stable-test-runner install.
prune_tree() {
    local tree="$1"
    [ "$(cat "$tree/SPEARKA-UPSTREAM-REVISION")" = "$revision" ] ||
        { echo "Unexpected Playwright revision; refusing to prune" >&2; exit 1; }
    for file in LICENSE NOTICE package.json package-lock.json utils/build/build.js; do
        [ -s "$tree/$file" ] || { echo "Missing $file; refusing to prune" >&2; exit 1; }
    done
    for dir in api test-api test-reporter-api electron-api mobile-api; do
        [ -d "$tree/docs/src/$dir" ] ||
            { echo "Missing API documentation $dir" >&2; exit 1; }
    done
    # These are exact upstream paths, not a recursive name filter over packages.
    rm -rf -- "$tree/tests" "$tree/browser_patches" "$tree/examples" \
        "$tree/.github" "$tree/.azure-pipelines" "$tree/.claude" "$tree/docs/src/images"
    rm -f -- "$tree/AGENTS.md" "$tree/.editorconfig" "$tree/.gitattributes" \
        "$tree/.gitignore" "$tree/CODE_OF_CONDUCT.md" "$tree/CONTRIBUTING.md" \
        "$tree/FILING_ISSUES.md" "$tree/SECURITY.md" "$tree/SUPPORT.md"
    find "$tree/docs/src" -maxdepth 1 -type f -name '*.md' -delete
}

if [ "${1:-}" = --prune-existing ] && [ "$#" = 1 ]; then
    [ -d "$dest" ] && [ ! -L "$dest" ] ||
        { echo "No regular vendored tree at $dest" >&2; exit 1; }
    prune_tree "$dest"
    echo "Pruned Playwright build source at $dest."
    exit 0
fi
[ "$#" = 0 ] || { echo "Usage: $0 [--prune-existing]" >&2; exit 1; }
[ ! -e "$dest" ] || { echo "$dest already exists; refusing to overwrite" >&2; exit 1; }
work="$(mktemp -d "$here/.vendor.XXXXXX")"
trap 'rm -rf -- "$work"' EXIT
git init -q "$work/source"
git -C "$work/source" fetch --depth=1 https://github.com/microsoft/playwright.git refs/tags/v1.66.0
[ "$(git -C "$work/source" rev-parse 'FETCH_HEAD^{commit}')" = "$revision" ] ||
    { echo "Playwright release revision mismatch" >&2; exit 1; }
mkdir "$work/tree"
git -C "$work/source" archive --format=tar "$revision" | tar -xf - -C "$work/tree"
for file in LICENSE NOTICE package.json package-lock.json; do
    [ -s "$work/tree/$file" ] || { echo "Missing upstream $file" >&2; exit 1; }
done
printf '%s\n' "$revision" > "$work/tree/SPEARKA-UPSTREAM-REVISION"
prune_tree "$work/tree"
mkdir -p "$(dirname "$dest")"
mv -T "$work/tree" "$dest"
echo "Imported Playwright v1.66.0 ($revision). Review and commit $dest."
