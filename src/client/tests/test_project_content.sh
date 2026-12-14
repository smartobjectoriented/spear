#!/bin/bash
# Exercise the source snapshot launcher against the real project overlay:
# the snapshot's intentional links to the image's resources, the merge of
# project content over them, TMPDIR, snapshot reuse, an explicit override,
# and the refusal of untrusted symlinks. Runs the real project-content.sh
# through a fake spear-chat; no network, no private content.
set -e
repo=$(cd "${1:?usage: $0 /path/to/spear-checkout}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
image="$tmp/image"
src="$tmp/checkout"
project="$tmp/project"
snapshots="$tmp/snapshots"
override="$tmp/override"
mkdir -p "$src/src/client/cli" "$src/client" "$src/bin" "$image/vector-store" "$override"
printf '# fixture\n' > "$src/client/README.md"
printf '#!/bin/sh\nexit 0\n' > "$src/bin/spear-rag-chat"
for resource in rules.d skills benches; do
    mkdir -p "$image/$resource" "$project/$resource"
    printf 'base\n' > "$image/$resource/base.txt"
    printf 'project\n' > "$project/$resource/project.txt"
done
printf 'index\n' > "$image/vector-store/index"
printf 'override\n' > "$override/base.txt"

# The fake spear-chat inspects the snapshot and the overlay within the very
# same launcher invocation: it asserts the snapshot layout before sourcing
# the overlay, then the merged result after.
cat > "$src/bin/spear-chat" <<'STUB'
#!/bin/bash
set -e
APP="$SPEAR_APP"
test -n "$APP"
test -L "$APP/rules.d"
test "$(readlink "$APP/rules.d")" = "$SPEAR_IMAGE_APP/rules.d"
# The big index stays a link into the image, never copied.
test -L "$APP/vector-store"
test "$(readlink "$APP/vector-store")" = "$SPEAR_IMAGE_APP/vector-store"
rules="${SPEAR_RULES_DIR:-$APP/rules.d}"
if [ -n "${SPEAR_PROJECT_PRIVATE:-}" ]; then
    . "$TEST_OVERLAY"
    grep -Fxq project "$SPEAR_RULES_DIR/project.txt"
    grep -Fxq project "$SPEAR_SKILLS_DIR/project.txt"
    grep -Fxq project "$SPEAR_BENCH_DIR/project.txt"
fi
grep -Fxq "$EXPECTED_MARKER" "$rules/base.txt"
printf '%s\n' "$APP"
STUB
chmod +x "$src/bin/spear-rag-chat" "$src/bin/spear-chat"

fail() { echo "FAIL: $*" >&2; exit 1; }
launch() {
    # The marker comes first, then the environment overrides; environment
    # assignments only, the launcher itself takes no arguments here.
    local marker="$1"; shift
    env -i PATH="$src/bin:/usr/bin:/bin" TMPDIR="$tmp" \
        SPEAR_SOURCE="$src" SPEAR_SOURCE_BIN="$src/bin" \
        SPEAR_IMAGE_APP="$image" SPEAR_SNAPSHOTS="$snapshots" \
        TEST_OVERLAY="$repo/docker/project-content.sh" \
        EXPECTED_MARKER="$marker" "$@" \
        bash "$repo/docker/spear-chat-source" 2>"$tmp/err" \
        || { cat "$tmp/err" >&2; return 1; }
}

base=$(launch base) || fail "plain source launch"
merged=$(launch base SPEAR_PROJECT_PRIVATE="$project") || fail "source launch with project overlay"
test "$base" = "$merged" || fail "second launch did not reuse the snapshot"
# The overlay's scratch directories honour TMPDIR.
ls -d "$tmp"/spear-project-content.* >/dev/null 2>&1 \
    || fail "overlay scratch directory not under TMPDIR"
echo 'PASS: overlay over the snapshot links, snapshot reused, TMPDIR honoured'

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
