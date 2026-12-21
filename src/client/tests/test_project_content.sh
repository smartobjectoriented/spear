#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Exercise the source snapshot launcher against the real project helper:
# the snapshot's intentional link to the image's knowledge, the merge of the
# project's published knowledge over the image's common store, TMPDIR,
# snapshot reuse and content hashing, and the refusal of a symlinked
# knowledge file. The fake spearka-chat stands for the image entrypoint, which
# merges again whenever SPEARKA_PROJECT_PRIVATE survives the launcher: no
# double merge. No network, no private content, no real sqlite.

set -e
repo=$(cd "${1:?usage: $0 /path/to/spearka-checkout}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
image="$tmp/image"
src="$tmp/checkout"
project="$tmp/project"
snapshots="$tmp/snapshots"
common="$tmp/common"
mkdir -p "$src/src/client/cli" "$src/client" "$src/bin" "$src/docker" \
    "$image/knowledge/rules.d" "$image/knowledge/index/base" "$project/client/knowledge/rag" \
    "$common"
cp "$repo/docker/project-content.sh" "$src/docker/"
printf '# fixture\n' > "$src/client/README.md"
# The checkout's helper carries a marker, so the test can prove the session
# ran the checkout's bytes (as copied into the snapshot), not the image's.
# The marker goes after the shebang: it must stay a valid helper.
{ head -n 1 "$src/docker/project-content.sh"; echo 'export TEST_SOURCE_OVERLAY=1'; tail -n +2 "$src/docker/project-content.sh"; } > "$src/docker/project-content.sh.new"
mv "$src/docker/project-content.sh.new" "$src/docker/project-content.sh"
printf 'base\n' > "$image/knowledge/rules.d/base.txt"
printf 'index\n' > "$image/knowledge/index/base/index"
printf 'knowledge\n' > "$project/client/knowledge/rag/knowledge.sqlite3"
printf 'image\n' > "$common/knowledge.sqlite3"
touch "$common/other-entry"

# The fake spearka-chat simulates the image entrypoint: SPEARKA_APP drives where
# it looks, and the merge would come from the image's own helper, only when
# SPEARKA_PROJECT_PRIVATE survived the launcher.
cat > "$src/bin/spearka-chat" <<'STUB'
#!/bin/bash
set -e
# setup consolidate --into DEST SRC --apply: no real sqlite, it appends SRC's
# bytes to DEST, which is all the merge check needs.
if [ "$1" = setup ]; then
    [ "$2" = consolidate ] || exit 0
    [ "$3" = --into ] || exit 1
    [ "$6" = --apply ] || exit 1
    cat "$5" >> "$4"
    exit 0
fi
# The launcher consumed SPEARKA_PROJECT_PRIVATE; the entrypoint must never
# see it, or it would merge a second time.
[ -z "${SPEARKA_PROJECT_PRIVATE:-}" ] \
    || { echo "fake entrypoint: SPEARKA_PROJECT_PRIVATE still set" >&2; exit 1; }
APP="${SPEARKA_APP:-$FAKE_IMAGE_APP}"
# The image's knowledge, its indexes with it, stays a link, never copied.
test -L "$APP/knowledge"
test "$(readlink "$APP/knowledge")" = "$FAKE_IMAGE_APP/knowledge"
grep -Fxq "$EXPECTED_MARKER" "$APP/knowledge/rules.d/base.txt"
if [ "${EXPECT_PROJECT_OVERLAY:-}" = 1 ]; then
    # The launcher ran the checkout's helper: merged knowledge, and the
    # image's entries reachable through links.
    grep -Fxq image "$SPEARKA_COMMON_STATE_DIR/knowledge.sqlite3"
    grep -Fxq knowledge "$SPEARKA_COMMON_STATE_DIR/knowledge.sqlite3"
    test -e "$SPEARKA_COMMON_STATE_DIR/other-entry"
else
    # Nothing to merge: the image's common store stands.
    test "$SPEARKA_COMMON_STATE_DIR" = "$FAKE_IMAGE_COMMON"
fi
printf '%s\n' "$APP"
STUB
chmod +x "$src/bin/spearka-chat"

fail() { echo "FAIL: $*" >&2; exit 1; }
launch() {
    # The marker comes first, then the environment overrides; environment
    # assignments only, the launcher itself takes no arguments here.
    local marker="$1"; shift
    env -i PATH="$src/bin:/usr/bin:/bin" TMPDIR="$tmp" \
        SPEARKA_SOURCE="$src" SPEARKA_SOURCE_BIN="$src/bin" \
        SPEARKA_IMAGE_APP="$image" SPEARKA_SNAPSHOTS="$snapshots" \
        FAKE_IMAGE_APP="$image" FAKE_IMAGE_HELPER="$repo/docker/project-content.sh" \
        SPEARKA_COMMON_STATE_DIR="$common" FAKE_IMAGE_COMMON="$common" \
        EXPECTED_MARKER="$marker" "$@" \
        bash "$repo/docker/spearka-chat-source" 2>"$tmp/err" \
        || { cat "$tmp/err" >&2; return 1; }
}

# The plain launch has no private content: the fixture expects no overlay.
base=$(launch base EXPECT_PROJECT_OVERLAY=0) || fail "plain source launch"
merged=$(launch base EXPECT_PROJECT_OVERLAY=1 SPEARKA_PROJECT_PRIVATE="$project") || fail "source launch with project overlay"
test "$base" = "$merged" || fail "second launch did not reuse the snapshot"
# --snapshot must not merge: no scratch directory for this invocation.
before=$(find "$tmp" -maxdepth 1 -name 'spearka-project-common.*' | wc -l)
snap=$(env -i PATH="$src/bin:/usr/bin:/bin" TMPDIR="$tmp" \
    SPEARKA_SOURCE="$src" SPEARKA_SOURCE_BIN="$src/bin" \
    SPEARKA_IMAGE_APP="$image" SPEARKA_SNAPSHOTS="$snapshots" \
    bash "$repo/docker/spearka-chat-source" --snapshot) || fail "--snapshot launch"
test "$snap" = "$merged" || fail "--snapshot produced a different snapshot"
after=$(find "$tmp" -maxdepth 1 -name 'spearka-project-common.*' | wc -l)
test "$after" = "$before" || fail "--snapshot merged the project's knowledge"
# The merge's scratch directories honour TMPDIR.
ls -d "$tmp"/spearka-project-common.* >/dev/null 2>&1 \
    || fail "merge scratch directory not under TMPDIR"
# The snapshot carries the helper the launcher sourced.
test -f "$snap/project-content.sh" || fail "snapshot has no project-content.sh"
echo 'PASS: knowledge merged under the snapshot links, snapshot reused, TMPDIR honoured'

# Changed helper bytes: a new snapshot, and the previous one keeps its bytes.
printf '# changed\n' >> "$src/docker/project-content.sh"
changed=$(launch base EXPECT_PROJECT_OVERLAY=1 SPEARKA_PROJECT_PRIVATE="$project") || fail "launch with changed helper"
test "$changed" != "$merged" || fail "changed helper did not change the snapshot"
grep -q 'changed' "$changed/project-content.sh" \
    || fail "new snapshot did not carry the changed helper"
# The old snapshot is immutable: it still holds the helper bytes it was made
# with, and the marker line proves it is the checkout's copy, not the image's.
grep -q 'TEST_SOURCE_OVERLAY' "$merged/project-content.sh" \
    || fail "old snapshot lost its original helper bytes"
grep -q 'changed' "$merged/project-content.sh" \
    && { echo 'FAIL: old snapshot was modified in place' >&2; exit 1; }
echo 'PASS: changed helper bytes produce a new snapshot, old snapshot unchanged'

# A symlinked knowledge file is not merged, and the launch says so.
knowledge="$project/client/knowledge/rag/knowledge.sqlite3"
mv "$knowledge" "$tmp/elsewhere.sqlite3"
ln -s "$tmp/elsewhere.sqlite3" "$knowledge"
launch base EXPECT_PROJECT_OVERLAY=0 SPEARKA_PROJECT_PRIVATE="$project" >/dev/null \
    || fail "launch with a symlinked knowledge file"
grep -F 'symlinked project knowledge ignored' "$tmp/err" >/dev/null \
    || fail "symlinked knowledge file not reported"
rm "$knowledge"
mv "$tmp/elsewhere.sqlite3" "$knowledge"
echo 'PASS: symlinked project knowledge ignored'

# A SPEARKA_PROJECT_PRIVATE that is itself a symlink is supported: only the
# knowledge file must not be one.
ln -s "$project" "$tmp/project-link"
launch base EXPECT_PROJECT_OVERLAY=1 SPEARKA_PROJECT_PRIVATE="$tmp/project-link" >/dev/null \
    || fail "launch through a symlinked spearka-private"
echo 'PASS: symlinked spearka-private accepted'
