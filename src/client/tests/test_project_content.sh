#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Exercise the source snapshot launcher against the real project overlay:
# the snapshot's intentional links to the image's resources, the merge of
# project content over them, TMPDIR, snapshot reuse and content hashing,
# an explicit override and the refusal of untrusted symlinks. The fake
# spear-chat stands for the old image entrypoint, which overlays again
# whenever SPEAR_PROJECT_PRIVATE survives the launcher: no double overlay.
# No network, no private content, no real sqlite.

set -e
repo=$(cd "${1:?usage: $0 /path/to/spear-checkout}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
image="$tmp/image"
src="$tmp/checkout"
project="$tmp/project"
snapshots="$tmp/snapshots"
override="$tmp/override"
common="$tmp/common"
mkdir -p "$src/src/client/cli" "$src/client" "$src/bin" "$src/docker" \
    "$image/vector-store" "$override" "$common"
cp "$repo/docker/project-content.sh" "$src/docker/"
printf '# fixture\n' > "$src/client/README.md"
printf '#!/bin/sh\nexit 0\n' > "$src/bin/spear-rag-chat"
# The checkout's helper carries a marker, so the test can prove the session
# ran the checkout's bytes (as copied into the snapshot), not the image's.
# The marker goes after the shebang: it must stay a valid helper.
{ head -n 1 "$src/docker/project-content.sh"; echo 'export TEST_SOURCE_OVERLAY=1'; tail -n +2 "$src/docker/project-content.sh"; } > "$src/docker/project-content.sh.new"
mv "$src/docker/project-content.sh.new" "$src/docker/project-content.sh"
for resource in rules.d skills benches; do
    mkdir -p "$image/$resource" "$project/$resource"
    printf 'base\n' > "$image/$resource/base.txt"
    printf 'project\n' > "$project/$resource/project.txt"
done
printf 'index\n' > "$image/vector-store/index"
printf 'override\n' > "$override/base.txt"
printf 'knowledge\n' > "$project/knowledge.sqlite3"
printf 'image\n' > "$common/knowledge.sqlite3"
touch "$common/other-entry"

# The fake spear-chat simulates the old image entrypoint: SPEAR_APP drives
# where it looks, but the overlay comes from the image's own helper and only
# when SPEAR_PROJECT_PRIVATE survived the launcher.
cat > "$src/bin/spear-chat" <<'STUB'
#!/bin/bash
set -e
# The launcher consumed SPEAR_PROJECT_PRIVATE; the old entrypoint must never
# see it, or it would overlay a second time.
[ -z "${SPEAR_PROJECT_PRIVATE:-}" ] \
    || { echo "fake entrypoint: SPEAR_PROJECT_PRIVATE still set" >&2; exit 1; }
APP="${SPEAR_APP:-$FAKE_IMAGE_APP}"
test -L "$APP/rules.d"
test "$(readlink "$APP/rules.d")" = "$FAKE_IMAGE_APP/rules.d"
# The big index stays a link into the image, never copied.
test -L "$APP/vector-store"
test "$(readlink "$APP/vector-store")" = "$FAKE_IMAGE_APP/vector-store"
if [ "${EXPECT_PROJECT_OVERLAY:-}" = 1 ]; then
    # The launcher ran the checkout's helper: the overlay it performed left
    # the merged directories and the knowledge.
    rules="${SPEAR_RULES_DIR:-$APP/rules.d}"
    skills="${SPEAR_SKILLS_DIR:-$APP/skills}"
    benches="${SPEAR_BENCH_DIR:-$APP/benches}"
    grep -Fxq project "$rules/project.txt"
    grep -Fxq project "$skills/project.txt"
    grep -Fxq project "$benches/project.txt"
    # Merged knowledge, and the image's entries reachable through links.
    grep -Fxq knowledge "$SPEAR_COMMON_STATE_DIR/knowledge.sqlite3"
    test -e "$SPEAR_COMMON_STATE_DIR/other-entry"
    grep -Fxq "$EXPECTED_MARKER" "${SPEAR_RULES_DIR:-$FAKE_IMAGE_APP/rules.d}/base.txt"
else
    # No private content: no overlay. The image's bytes stand.
    grep -Fxq "$EXPECTED_MARKER" "${SPEAR_RULES_DIR:-$FAKE_IMAGE_APP/rules.d}/base.txt"
fi
printf '%s\n' "$APP"
STUB
chmod +x "$src/bin/spear-rag-chat" "$src/bin/spear-chat"

# Fake spear-setup: no real sqlite. consolidate --into DEST SRC --apply
# appends SRC's bytes to DEST, which is all the merge check needs.
cat > "$src/bin/spear-setup" <<'STUB'
#!/bin/bash
set -e
[ "$1" = consolidate ] || exit 0
[ "$2" = --into ] || exit 1
dest="$3"; src="$4"
[ "$5" = --apply ] || exit 1
cat "$src" >> "$dest"
STUB
chmod +x "$src/bin/spear-setup"

fail() { echo "FAIL: $*" >&2; exit 1; }
launch() {
    # The marker comes first, then the environment overrides; environment
    # assignments only, the launcher itself takes no arguments here.
    local marker="$1"; shift
    env -i PATH="$src/bin:/usr/bin:/bin" TMPDIR="$tmp" \
        SPEAR_SOURCE="$src" SPEAR_SOURCE_BIN="$src/bin" \
        SPEAR_IMAGE_APP="$image" SPEAR_SNAPSHOTS="$snapshots" \
        FAKE_IMAGE_APP="$image" FAKE_IMAGE_HELPER="$repo/docker/project-content.sh" \
        SPEAR_COMMON_STATE_DIR="$common" \
        EXPECTED_MARKER="$marker" "$@" \
        bash "$repo/docker/spear-chat-source" 2>"$tmp/err" \
        || { cat "$tmp/err" >&2; return 1; }
}

# The plain launch has no private content: the fixture expects no overlay.
base=$(launch base EXPECT_PROJECT_OVERLAY=0) || fail "plain source launch"
merged=$(launch base EXPECT_PROJECT_OVERLAY=1 SPEAR_PROJECT_PRIVATE="$project") || fail "source launch with project overlay"
test "$base" = "$merged" || fail "second launch did not reuse the snapshot"
# --snapshot must not overlay: no scratch directory for this invocation.
before=$(find "$tmp" -maxdepth 1 -name 'spear-project-content.*' | wc -l)
snap=$(env -i PATH="$src/bin:/usr/bin:/bin" TMPDIR="$tmp" \
    SPEAR_SOURCE="$src" SPEAR_SOURCE_BIN="$src/bin" \
    SPEAR_IMAGE_APP="$image" SPEAR_SNAPSHOTS="$snapshots" \
    bash "$repo/docker/spear-chat-source" --snapshot) || fail "--snapshot launch"
test "$snap" = "$merged" || fail "--snapshot produced a different snapshot"
after=$(find "$tmp" -maxdepth 1 -name 'spear-project-content.*' | wc -l)
test "$after" = "$before" || fail "--snapshot applied the project overlay"
# The overlay's scratch directories honour TMPDIR.
ls -d "$tmp"/spear-project-content.* >/dev/null 2>&1 \
    || fail "overlay scratch directory not under TMPDIR"
# The snapshot carries the helper the launcher sourced.
test -f "$snap/project-content.sh" || fail "snapshot has no project-content.sh"
echo 'PASS: overlay over the snapshot links, snapshot reused, TMPDIR honoured'

# Changed helper bytes: a new snapshot, and the previous one keeps its bytes.
printf '# changed\n' >> "$src/docker/project-content.sh"
changed=$(launch base EXPECT_PROJECT_OVERLAY=1 SPEAR_PROJECT_PRIVATE="$project") || fail "launch with changed helper"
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

launch override SPEAR_PROJECT_PRIVATE="$project" SPEAR_RULES_DIR="$override" >/dev/null \
    || fail "explicit resource override"
echo 'PASS: explicit resource override participates in the overlay'

ln -s "$image/rules.d/base.txt" "$project/rules.d/link"
if launch base SPEAR_PROJECT_PRIVATE="$project" >"$tmp/out"; then
    echo 'FAIL: nested project symlink accepted' >&2
    exit 1
fi
grep -F 'symlink in project content' "$tmp/err"
rm "$project/rules.d/link"
echo 'PASS: nested project symlink rejected'

ln -s "$image/rules.d/base.txt" "$image/skills/link"
if launch base SPEAR_PROJECT_PRIVATE="$project" >"$tmp/out"; then
    echo 'FAIL: nested shipped symlink accepted' >&2
    exit 1
fi
grep -F 'symlink in shipped content' "$tmp/err"
rm "$image/skills/link"
echo 'PASS: nested shipped symlink rejected'

# A SPEAR_PROJECT_PRIVATE that is itself a symlink is supported: only nested
# links inside it, and links inside the resource directories, are refused.
