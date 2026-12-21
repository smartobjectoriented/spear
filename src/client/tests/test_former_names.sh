#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# What was set up under the name SPEAR, before 0.7: settings, directories, a
# project's private directory and images keep working.

set -e
repo=$(cd "${1:?usage: $0 /path/to/spearka-checkout}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

names() { sed -n '/^# >>> former names/,/^# <<< former names/p' "$1"; }
[ -n "$(names "$repo/scripts/common/former-names.sh")" ] || fail "no functions"
[ "$(names "$repo/scripts/common/former-names.sh")" = "$(names "$repo/scripts/docker/spearka")" ] ||
    fail "the launcher's copy of former-names.sh differs"

for name in $(compgen -e | grep -E '^SPEAR(KA)?_'); do unset "$name"; done
export HOME="$tmp/home" XDG_CONFIG_HOME="" XDG_DATA_HOME="" XDG_STATE_HOME=""
mkdir -p "$HOME/.config/spear" "$HOME/.local/state/spear" "$tmp/bin" "$tmp/proj/spear-private/scripts"

# Variables: the present name wins, an export stays one, and a file reads and
# sets either name.

cat > "$tmp/conf" <<'SH'
SPEAR_KEPT="${SPEAR_KEPT:-default}"
SPEAR_SET="${SPEAR_SET:-default}"
export SPEAR_EXPORTED=e
SPEARKA_PRESENT=new
SPEAR_LATER=file
SH
out="$(SPEAR_KEPT=env SPEAR_BOTH=old SPEARKA_BOTH=new SPEARKA_PRESENT=old SPEARKA_LATER=env bash -euc '
    . "$1"
    spearka_source "$2"
    echo "$SPEARKA_KEPT $SPEARKA_SET $SPEARKA_BOTH $SPEARKA_PRESENT $SPEARKA_LATER ${SPEAR_KEPT-unset}"
    bash -c "echo \$SPEARKA_EXPORTED \$SPEARKA_KEPT"
    . "$3/scripts/common/spearka-bin.sh"
    spearka_config_dir
    spearka_state_dir
    mkdir "$HOME/.config/spearka"
    spearka_config_dir' _ "$repo/scripts/common/former-names.sh" "$tmp/conf" "$repo")"
rmdir "$HOME/.config/spearka"
[ "$out" = "env default new new file unset
e env
$HOME/.config/spear
$HOME/.local/state/spear
$HOME/.config/spearka" ] || fail "names: $out"

# The launcher in a project of that time, with an image of that time, then
# with a present one.

launcher="$tmp/proj/spear-private/scripts/spearka"
cp "$repo/scripts/docker/spearka" "$launcher"
echo 'SPEAR_API_BASE=http://127.0.0.1:9/v1' > "$HOME/.config/spear/local.conf"
printf 'SPEAR_PROJECT_LOCAL_IMAGE=spear:t\nSPEAR_PROJECT_REGISTRY_IMAGE=spear:t\n' > "$tmp/proj/spear-private/image.env"
echo 'export SPEAR_PROJECT_CORPORA=p' > "$tmp/proj/spear-private/local.conf"
cat > "$tmp/bin/docker" <<'SH'
#!/bin/bash
case "$1" in
    ps) echo cafe ;;
    inspect) [ ! -e "$HOME/present" ] || echo SPEARKA_ROOT=/opt/spear; echo SPEAR_ROOT=/opt/spear ;;
    exec)
        case "$*" in *"grep -qa"*) exit ;; esac
        printf '<%s>' "$@"; echo ;;
esac
SH
chmod +x "$tmp/bin/docker"
export PATH="$tmp/bin:$PATH"
cd "$tmp/proj"

[[ "$("$launcher" --chat --ask)" == *"<cafe><spear-chat><--events><--ask>" ]] || fail "former image: $("$launcher" --chat --ask)"
[[ "$("$launcher" --attach)" == *"<cafe><spear-shell>" ]] || fail "former shell"
touch "$HOME/present"
[[ "$("$launcher" --chat --ask)" == *"<cafe><spearka-chat><--events><--ask>" ]] || fail "present image"

# The programs, when they are built.

if [ -x "$repo/bin/spearka-chat" ]; then
    out="$(SPEAR_CONFIG_DIR="$tmp/named" "$repo/bin/spearka-chat" corpus list 2>&1 || true)"
    [ ! -e "$HOME/.config/spearka" ] || fail "spearka-chat made a directory beside the former one: $out"
    [ "$(readlink "$repo/bin/spear-chat")" = spearka-chat ] || fail "no former name in bin/"
fi

# The commands' former names in an image.

ln -s "$repo/docker/former-command" "$tmp/bin/spear-shell"
printf '#!/bin/sh\necho "present $*"\n' > "$tmp/bin/spearka-shell"
chmod +x "$tmp/bin/spearka-shell"
[ "$(spear-shell a)" = "present a" ] || fail "former command"
! SPEAR_LAUNCH_ROOT=/x spear-shell 2>/dev/null || fail "a former launcher was accepted"

echo "former names: ok"
