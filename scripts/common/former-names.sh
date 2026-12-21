# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# SPEARKA was SPEAR before 0.7. A machine or a project set up then keeps
# working for one version: its SPEAR_* settings and its directories named
# spear are still read. scripts/docker/spearka, which travels alone, carries
# a copy of the functions below; test_former_names.sh compares the two.

# >>> former names

# spearka_user_dir BASE prints BASE/spearka, or the former BASE/spear while
# only that one exists.

spearka_user_dir() {
	if [ ! -e "$1/spearka" ] && [ -d "$1/spear" ]; then
		printf '%s/spear\n' "$1"
	else
		printf '%s/spearka\n' "$1"
	fi
}

# spearka_private ROOT prints the private tree of the project at ROOT:
# ROOT/spearka-private, or the former ROOT/spear-private while only that one
# exists.

spearka_private() {
	if [ ! -e "$1/spearka-private" ] && [ -d "$1/spear-private" ]; then
		printf '%s/spear-private\n' "$1"
	else
		printf '%s/spearka-private\n' "$1"
	fi
}

# spearka_adopt_names gives every SPEAR_* variable its present name, which
# wins when both are set.

spearka_adopt_names() {
	local _old _new

	for _old in ${!SPEAR_@}; do
		_new="SPEARKA_${_old#SPEAR_}"

		if [ -z "${!_new+x}" ]; then
			printf -v "$_new" '%s' "${!_old}"
			case "${!_old@a}" in *x*) export "${_new?}" ;; esac
		fi

		unset "$_old"
	done
}

# spearka_source FILE reads a shell configuration written with either names.
# The file sees the present values under the former names too, so that
# SPEAR_X="${SPEAR_X:-default}" keeps its meaning.

spearka_source() {
	local _old _new _status=0
	local -A _before=()

	for _new in ${!SPEARKA_@}; do
		_old="SPEAR_${_new#SPEARKA_}"
		_before[$_old]="${!_new}"
		printf -v "$_old" '%s' "${!_new}"
	done

	# shellcheck disable=SC1090
	. "$1" || _status=$?

	for _old in ${!SPEAR_@}; do
		_new="SPEARKA_${_old#SPEAR_}"

		if [ -z "${_before[$_old]+x}" ] || [ "${_before[$_old]}" != "${!_old}" ]; then
			printf -v "$_new" '%s' "${!_old}"
		fi

		case "${!_old@a}" in *x*) export "${_new?}" ;; esac
		unset "$_old"
	done

	return $_status
}

# <<< former names

spearka_adopt_names
