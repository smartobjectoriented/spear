# Sourced by the scripts that start harness programs. Finds the programs and
# the tree whose data files they read, and exports both:
#
#     SPEAR_BIN_DIR   the programs; each finds its siblings there too
#     SPEAR_ROOT      the tree holding client/, server/ and scripts/
#
# An explicit SPEAR_BIN_DIR wins. Otherwise the CMake build of this checkout
# (build/bin), the bin/ of a kit that carries a few programs (an image's
# bootstrap kit), then the programs installed on the PATH.

_spear_tree="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
: "${SPEAR_ROOT:=$_spear_tree}"
export SPEAR_ROOT

if [ -z "${SPEAR_BIN_DIR:-}" ]; then
	if [ -x "$_spear_tree/build/bin/spear-rag-chat" ]; then
		SPEAR_BIN_DIR="$_spear_tree/build/bin"
	elif compgen -G "$_spear_tree/bin/spear-*" >/dev/null; then
		SPEAR_BIN_DIR="$_spear_tree/bin"
	elif _spear_prog="$(command -v spear-rag-chat 2>/dev/null)"; then
		SPEAR_BIN_DIR="$(dirname "$(readlink -f "$_spear_prog")")"
	fi
fi

[ -z "${SPEAR_BIN_DIR:-}" ] || export SPEAR_BIN_DIR
unset _spear_tree _spear_prog

# spear_program NAME prints the path of one program; when it is missing, it
# says how to build it and fails.

spear_program() {
	if [ -n "${SPEAR_BIN_DIR:-}" ] && [ -x "$SPEAR_BIN_DIR/$1" ]; then
		printf '%s\n' "$SPEAR_BIN_DIR/$1"
		return 0
	fi

	echo "harness program missing: $1 (looked in ${SPEAR_BIN_DIR:-build/bin and the PATH})" >&2
	echo "  build it: cmake -S $SPEAR_ROOT -B $SPEAR_ROOT/build && cmake --build $SPEAR_ROOT/build" >&2
	return 1
}
