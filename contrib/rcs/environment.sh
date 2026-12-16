# SPDX-License-Identifier: GPL-3.0-or-later
# Sourced by the offline utilities. An import may be launched by a Git hook.
# Ignore the invoking repository and local Git configuration, including
# external filter commands, while allowing a choice of object format.
for variable in "${!GIT_@}"; do
	[[ $variable == GIT_DEFAULT_HASH ]] || unset "$variable"
done
unset CDPATH RCSINIT
export LC_ALL=C TZ=UTC GIT_NO_REPLACE_OBJECTS=1
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null

# Command substitution would silently strip trailing newlines, even those
# in a symlink target. Check the resolved spelling before returning it.
rcs_path() {
	local path
	IFS= read -r -d '' path < <(realpath -z "$1" -- "$2") || return 1
	[[ $path != *[$'\n\r\t']* ]] || {
		printf 'Unsupported tab or line break in %q\n' "$path" >&2
		return 1
	}
	printf '%s\n' "$path"
}
