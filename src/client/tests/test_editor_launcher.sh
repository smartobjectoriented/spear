#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# The launcher's VS Code support with a fake docker: what the panel's wrapper
# runs in and out of a project, and what is written in VS Code's settings.

set -e
repo=$(cd "${1:?usage: $0 /path/to/spear-checkout}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

export HOME="$tmp/home" XDG_CONFIG_HOME="" XDG_DATA_HOME="" XDG_STATE_HOME="" SPEAR_CONFIG_DIR="" SPEAR_STATE_DIR=""
mkdir -p "$tmp/bin" "$tmp/lib" "$HOME/.config/Code/User" "$tmp/proj/spear-private/scripts" "$tmp/proj/sub dir" "$tmp/other"
cp "$repo/scripts/docker/spear" "$tmp/lib/spear"
cp "$repo/scripts/docker/spear" "$tmp/proj/spear-private/scripts/spear"
printf 'SPEAR_PROJECT_LOCAL_IMAGE=spear:t\nSPEAR_PROJECT_REGISTRY_IMAGE=spear:t\n' > "$tmp/proj/spear-private/image.env"
echo 'export SPEAR_PROJECT_CORPORA=p' > "$tmp/proj/spear-private/local.conf"

cat > "$tmp/bin/docker" <<'SH'
#!/bin/bash
case "$1" in
    ps) [ -e "$HOME/no-container" ] || echo cafe ;;
    run) echo "$@" >> "$HOME/runs"; rm -f "$HOME/no-container" ;;
    exec)
        case "$*" in
            *"cat /opt/spear/vscode/spear.vsix") echo vsix; exit ;;
            *"grep -qa"*) [ ! -e "$HOME/old-image" ]; exit ;;
        esac
        printf '<%s>' "$@"; echo; cat ;;
    stop) echo "$@" >> "$HOME/stopped" ;;
esac
SH
printf '#!/bin/sh\necho "host claude: $*"\n' > "$tmp/bundled"
printf '#!/bin/sh\necho "$@" >> "$HOME/code-calls"\n' > "$tmp/bin/code"
chmod +x "$tmp/bin/docker" "$tmp/bin/code" "$tmp/bundled"
export PATH="$tmp/bin:$PATH"

# In a project: the container, at the host's path, stdin and arguments whole,
# without the bundled program nor the host's secrets.

cd "$tmp/proj/sub dir"
out="$(echo '{"in":1}' | CLAUDE_CODE_ENTRYPOINT=x CLAUDE_CODE_OAUTH_TOKEN=y ANTHROPIC_API_KEY=z \
    "$tmp/lib/spear" --claude "$tmp/bundled" --input-format stream-json 'a b')"
case "$out" in *"<-w><$tmp/proj/sub dir><cafe>"*) ;; *) fail "directory: $out" ;; esac
case "$out" in *"<--input-format><stream-json><a b>"*) ;; *) fail "arguments: $out" ;; esac
case "$out" in *'{"in":1}') ;; *) fail "stdin: $out" ;; esac
case "$out" in *"<-e><CLAUDE_CODE_ENTRYPOINT>"*) ;; *) fail "environment: $out" ;; esac
case "$out" in *TOKEN*|*API_KEY*|*bundled*) fail "leaked: $out" ;; esac

"$tmp/lib/spear" --stop >/dev/null
grep -q cafe "$HOME/stopped" || fail "--stop stopped nothing"

# The SPEAR panel: spear-chat's events, at the host's path, without a terminal;
# an image that has none is said as an event.

out="$(echo '{"type":"message"}' | SPEAR_API_BASE=http://127.0.0.1:9/v1 "$tmp/lib/spear" --chat --ask --session 'a b' 2>/dev/null)"
case "$out" in
    *"<exec><-i><-w><$tmp/proj/sub dir><cafe><spear-chat><--events><--ask><--session><a b>"*'{"type":"message"}') ;;
    *) fail "chat: $out" ;;
esac
touch "$HOME/old-image"
out="$(SPEAR_API_BASE=http://127.0.0.1:9/v1 "$tmp/lib/spear" --chat </dev/null 2>/dev/null)" && fail "an old image was accepted"
[ "$(echo "$out" | jq -r .code)" = old_image ] || fail "old image: $out"

# Elsewhere: the host's own program, untouched.

cd "$tmp/other"
[ "$("$tmp/lib/spear" --claude "$tmp/bundled" -p 'a b')" = "host claude: -p a b" ] || fail "outside a project"

# The settings keep their comments and other keys, and a second run adds nothing.

conf="$HOME/.config/Code/User/settings.json"
printf '// mine\n{\n    // kept\n    "a": 1\n}\n' > "$conf"
"$tmp/lib/spear" --vscode >/dev/null
grep -q '// kept' "$conf" && grep -q '"a": 1' "$conf" || fail "settings lost: $(cat "$conf")"
sed '/^ *\/\//d' "$conf" | jq -e '."terminal.integrated.profiles.linux"."spear-chat".args == ["--attach","spear-chat","--ask"]
    and (."claudeCode.claudeProcessWrapper" | endswith("/claude-wrapper"))' >/dev/null || fail "settings: $(cat "$conf")"
cp "$conf" "$tmp/once"
"$tmp/lib/spear" --vscode >/dev/null
cmp -s "$conf" "$tmp/once" || fail "a second run changed the settings"
[ "$("$HOME/.local/share/spear/claude-wrapper" "$tmp/bundled" hi)" = "host claude: hi" ] || fail "the wrapper"

[ -x "$HOME/.local/share/spear/chat-wrapper" ] || fail "no wrapper for the panel"

# In a project, the image's extension is installed.

(cd "$tmp/proj" && "$tmp/lib/spear" --vscode >/dev/null)
[ "$(cat "$HOME/.local/share/spear/spear.vsix")" = vsix ] || fail "no extension file"
grep -q -- "--install-extension $HOME/.local/share/spear/spear.vsix --force" "$HOME/code-calls" || fail "not installed"

# The container started for the editor is of the image asked for.

touch "$HOME/no-container"
(cd "$tmp/proj" && "$tmp/lib/spear" --image spear:other --vscode >/dev/null 2>&1) || true
grep -q "spear:other" "$HOME/runs" || fail "--image did not reach the container: $(cat "$HOME/runs")"

echo "editor launcher: ok"
