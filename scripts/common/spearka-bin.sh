# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Sourced by the scripts that start harness programs. Finds the programs and
# the tree whose data files they read, and exports both:
#
#     SPEARKA_BIN_DIR   the programs; each finds its siblings there too
#     SPEARKA_ROOT      the tree holding client/, server/ and scripts/
#
# An explicit SPEARKA_BIN_DIR wins. Otherwise the bin/ of this tree, where the
# build puts the programs (or where an image's bootstrap kit carries a few),
# then the programs installed on the PATH.
#
# It also gives the two per-user directories the programs use, resolved as
# they resolve them (spearka_config_dir, spearka_state_dir), and moves the
# machine files an older checkout kept in client/ there, and the rules,
# skills and benches it kept in client/ to client/knowledge/.

. "$(dirname "${BASH_SOURCE[0]}")/former-names.sh"

_spearka_tree="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
: "${SPEARKA_ROOT:=$_spearka_tree}"
export SPEARKA_ROOT

if [ -z "${SPEARKA_BIN_DIR:-}" ]; then
	if compgen -G "$_spearka_tree/bin/spearka-*" >/dev/null; then
		SPEARKA_BIN_DIR="$_spearka_tree/bin"
	elif _spearka_prog="$(command -v spearka-network-watch 2>/dev/null)"; then
		SPEARKA_BIN_DIR="$(dirname "$(readlink -f "$_spearka_prog")")"
	fi
fi

[ -z "${SPEARKA_BIN_DIR:-}" ] || export SPEARKA_BIN_DIR
unset _spearka_tree _spearka_prog

# spearka_program NAME prints the path of one program; when it is missing, it
# says how to build it and fails.

spearka_program() {
	if [ -n "${SPEARKA_BIN_DIR:-}" ] && [ -x "$SPEARKA_BIN_DIR/$1" ]; then
		printf '%s\n' "$SPEARKA_BIN_DIR/$1"
		return 0
	fi

	echo "harness program missing: $1 (looked in ${SPEARKA_BIN_DIR:-bin/ and the PATH})" >&2
	echo "  build it: cmake -S $SPEARKA_ROOT -B $SPEARKA_ROOT/build && cmake --build $SPEARKA_ROOT/build" >&2
	return 1
}

# spearka_config_dir prints where this machine's configuration lives:
# SPEARKA_CONFIG_DIR, else $XDG_CONFIG_HOME/spearka, else ~/.config/spearka.
# spearka_state_dir prints where sessions accumulate: SPEARKA_STATE_DIR, else
# $XDG_STATE_HOME/spearka, else ~/.local/state/spearka. A relative XDG value is
# ignored, as the specification requires.

spearka_config_dir() {
	if [ -n "${SPEARKA_CONFIG_DIR:-}" ]; then
		printf '%s\n' "$SPEARKA_CONFIG_DIR"
	else
		case "${XDG_CONFIG_HOME:-}" in
			/*) spearka_user_dir "$XDG_CONFIG_HOME" ;;
			*) spearka_user_dir "$HOME/.config" ;;
		esac
	fi
}

spearka_state_dir() {
	if [ -n "${SPEARKA_STATE_DIR:-}" ]; then
		printf '%s\n' "$SPEARKA_STATE_DIR"
	else
		case "${XDG_STATE_HOME:-}" in
			/*) spearka_user_dir "$XDG_STATE_HOME" ;;
			*) spearka_user_dir "$HOME/.local/state" ;;
		esac
	fi
}

# spearka_conf_set FILE NAME VALUE sets one assignment of a shell configuration
# file in place: every NAME= or export NAME= line takes the value, export
# kept; without one, the assignment is appended. Other lines are untouched.

spearka_conf_set() {
	local file="$1" name="$2" value tmp
	value="$(printf '%q' "$3")"
	[ -e "$file" ] || { mkdir -p "$(dirname "$file")" && : > "$file"; } || return 1
	tmp="$(mktemp "$file.XXXXXX")" || return 1
	if SPEARKA_CONF_VALUE="$value" awk -v name="$name" '
		BEGIN { value = ENVIRON["SPEARKA_CONF_VALUE"] }
		$0 ~ "^[ \t]*(export[ \t]+)?" name "=" {
			match($0, "^[ \t]*(export[ \t]+)?")
			print substr($0, 1, RLENGTH) name "=" value
			done = 1
			next
		}
		{ print }
		END { if (!done) print name "=" value }' "$file" > "$tmp" &&
		cat "$tmp" > "$file"; then
		rm -f "$tmp"
		return 0
	fi
	rm -f "$tmp"
	return 1
}

# _spearka_migrate_knowledge moves what a user dropped in the checkout's former
# client/rules.d, client/skills and client/benches to the same place under
# client/knowledge/, the harness's knowledge layer. A name already there is
# left where it was, and said.

_spearka_migrate_knowledge() {
	local client="$1/client" dir entry globbing
	[ -e "$1/.git" ] && [ -d "$client/knowledge" ] && [ -w "$client" ] || return 0
	globbing="$(shopt -p nullglob dotglob)"
	shopt -s nullglob dotglob
	for dir in rules.d skills benches; do
		[ -d "$client/$dir" ] && [ ! -L "$client/$dir" ] || continue
		for entry in "$client/$dir"/*; do
			case "${entry##*/}" in README|README.md) continue ;; esac
			if [ -e "$client/knowledge/$dir/${entry##*/}" ]; then
				echo "spearka: $entry left in place: client/knowledge/$dir has one" >&2
				continue
			fi
			mkdir -p "$client/knowledge/$dir" && mv "$entry" "$client/knowledge/$dir/" &&
				echo "spearka: moved $entry -> $client/knowledge/$dir/" >&2
		done
		rmdir "$client/$dir" 2>/dev/null || true
	done
	eval "$globbing"
	return 0
}

# _spearka_migrate_client moves the untracked machine files of a checkout's
# client/ to the configuration and state directories, once. Nothing is
# deleted: what cannot take its new place goes to
# <state>/migrated-from-client/<time>/. Only names known to have been written
# there are looked at, and a file git tracks is never moved; without git,
# nothing is.

_spearka_migrate_client() {
	local tree="$1" client="$1/client" config state had_state stamp backup="" name src adopted=""
	local found=() pending=() tracked globbing
	local conf_names=(local.conf machine.env local.conf.bak machine.env.bak projects.json
		capabilities.json active-model.conf active-embedder.conf active-gpu.conf
		active-embed-remote.conf active-embed-remote-cmd.conf active-embed-url.conf
		active-lora.conf)
	local index_names=(vector-store chromadb)
	local state_globs=('history*.json' 'history*.json.lock' 'history*.jsonl' 'memories-*.md' '*.migrated.json'
		.input_history audit trajectories.jsonl standards rules-learned.md
		experience.jsonl 'trajectory-learning.sqlite3*' 'knowledge.sqlite3*'
		training-execution.json projects active-backend.conf llama-server.log)

	# A checkout's client directory, which this user may write; never an
	# image's, nor the bootstrap kit's.

	[ -e "$tree/.git" ] && [ -f "$client/spearka-chat.sh" ] && [ -w "$client" ] || return 0

	globbing="$(shopt -p nullglob dotglob)"
	shopt -s nullglob dotglob
	for name in "${conf_names[@]}" "${index_names[@]}" "${state_globs[@]}"; do
		for src in "$client"/$name; do
			found+=("${src##*/}")
		done
	done
	eval "$globbing"
	[ ${#found[@]} -gt 0 ] || return 0

	command -v git >/dev/null 2>&1 || return 0
	tracked="$(git -C "$client" ls-files -- "${found[@]}" 2>/dev/null)" || return 0

	config="$(spearka_config_dir)"
	stamp="$(date +%Y%m%d-%H%M%S)"

	_spearka_mig_untracked() {
		local line
		while IFS= read -r line; do
			[ "${line%%/*}" = "$1" ] && return 1
		done <<<"$tracked"
		[ -e "$client/$1" ] || [ -L "$client/$1" ]
	}
	_spearka_mig_backup() {
		if [ -z "$backup" ]; then
			backup="$state/migrated-from-client/$stamp"
			mkdir -p "$backup" || return 1
		fi
		mv "$1" "$backup/" && echo "spearka: moved $1 -> $backup/" >&2
	}
	_spearka_mig_move() {
		mkdir -p "$(dirname "$2")" && mv "$1" "$2" && echo "spearka: moved $1 -> $2" >&2
	}

	# The assignments of $1 to a variable $2 does not set, appended to $2.

	_spearka_mig_missing() {
		local line var added=""
		while IFS= read -r line; do
			[[ "$line" =~ ^[[:space:]]*(export[[:space:]]+)?([A-Za-z_][A-Za-z0-9_]*)= ]] || continue
			var="${BASH_REMATCH[2]}"
			[ "$var" != SPEARKA_STATE_DIR ] || continue
			grep -Eq "^[[:space:]]*(export[[:space:]]+)?$var=" "$2" 2>/dev/null && continue
			[ -n "$added" ] || printf '\n# Settings of %s that %s lacked.\n' "$1" "$2" >> "$2"
			printf '%s\n' "$line" >> "$2" && added=1
		done < "$1"
		[ -z "$added" ] || echo "spearka: added the settings of $1 missing from $2" >&2
	}

	# 1. local.conf, machine.env being its former name. What the
	# configuration directory already holds stays first; the client copy is
	# appended to it.

	# The old code read machine.env only when there was no local.conf: beside
	# one, it goes to the backup, and only its settings the configuration
	# lacks are added to it.
	#
	# SPEARKA_STATE_DIR is left out: it decides where the state goes below.

	mkdir -p "$config" || return 0
	for name in local.conf machine.env; do
		_spearka_mig_untracked "$name" || continue
		src="$client/$name"
		if [ "$name" = machine.env ] && [ -e "$client/local.conf" -o -n "$adopted" ]; then
			_spearka_mig_missing "$src" "$config/local.conf"
			pending+=("$src")
			continue
		fi
		adopted=1
		if [ ! -e "$config/local.conf" ]; then
			_spearka_mig_move "$src" "$config/local.conf"
		else
			{
				printf '\n# Appended from %s when it left client/.\n' "$src"
				cat "$src"
			} >> "$config/local.conf" && echo "spearka: appended $src to $config/local.conf" >&2
			pending+=("$src")
		fi
	done

	# The old code kept the session state in client/ unless SPEARKA_STATE_DIR
	# named a directory, in the environment or in local.conf.

	had_state="${SPEARKA_STATE_DIR:-}"
	if [ -z "$had_state" ] && [ -r "$config/local.conf" ]; then
		had_state="$(. "$config/local.conf" >/dev/null 2>&1 </dev/null
			printf '%s' "${SPEARKA_STATE_DIR:-}")"
	fi
	state="${had_state:-$(spearka_state_dir)}"

	for src in "${pending[@]}"; do
		_spearka_mig_backup "$src"
	done

	# 2. The rest of the configuration.

	for name in "${conf_names[@]}"; do
		case "$name" in local.conf|machine.env) continue ;; esac
		_spearka_mig_untracked "$name" || continue
		if [ -e "$config/$name" ]; then
			_spearka_mig_backup "$client/$name"
		else
			_spearka_mig_move "$client/$name" "$config/$name"
		fi
	done

	# 3. The index: the old code always used client's, whatever the state.

	for name in "${index_names[@]}"; do
		_spearka_mig_untracked "$name" || continue
		[ ! -e "$state/$name" ] || _spearka_mig_backup "$state/$name" || continue
		_spearka_mig_move "$client/$name" "$state/$name"
	done

	# 4. The session state: stale when a state directory was named, the
	# live copy otherwise.

	shopt -s nullglob dotglob
	for name in "${state_globs[@]}"; do
		for src in "$client"/$name; do
			_spearka_mig_untracked "${src##*/}" || continue
			if [ -n "$had_state" ] || [ -e "$state/${src##*/}" ]; then
				_spearka_mig_backup "$src"
			else
				_spearka_mig_move "$src" "$state/${src##*/}"
			fi
		done
	done
	eval "$globbing"

	[ -z "$backup" ] || echo "spearka: what did not take a new place is in $backup" >&2
	unset -f _spearka_mig_untracked _spearka_mig_backup _spearka_mig_move
	return 0
}

_spearka_migrate_client "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)" || true
_spearka_migrate_knowledge "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)" || true
