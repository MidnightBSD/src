#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Exercise the network catalog without touching the host repository.
set -eu
. "$(dirname "$0")/../scripts/package-network.subr"

workdir=$(mktemp -d -t package-network)
trap 'rm -rf "$workdir"' EXIT
trap 'exit 1' HUP INT TERM
TAB=$(printf '\t')
CATALOG=$workdir/catalog.tsv
INSTALLER_LIST=$workdir/installer.tsv

target_mport()
{
	echo "$*" >> "$workdir/calls"
	case "$*" in
	index) [ "$mode" != offline ] ;;
	"-U catalog")
		cat "$workdir/input"
		[ "$mode" != interrupted ] ;;
	*) return 1 ;;
	esac
}

mode=online
cat > "$workdir/input" <<'ROWS'
git	2.0	Version control	devel
git	2.0	Version control	www
midnightbsd-desktop	2.6.9_1	MidnightBSD desktop	core
other	1.0,1	Search only	-
zsh	5.9	Shell	shells
ROWS
network_catalog
printf 'index\n-U catalog\n' > "$workdir/expected"
cmp "$workdir/expected" "$workdir/calls"
cat > "$workdir/catalog.ok" <<'ROWS'
git	2.0	Version control	Network
midnightbsd-desktop	2.6.9_1	MidnightBSD desktop	Network
other	1.0,1	Search only	Network
zsh	5.9	Shell	Network
ROWS
cat > "$workdir/installer.ok" <<'ROWS'
midnightbsd-desktop	2.6.9_1	MidnightBSD desktop	on
zsh	5.9	Shell	off
git	2.0	Version control	off
ROWS
cmp "$workdir/catalog.ok" "$CATALOG"
cmp "$workdir/installer.ok" "$INSTALLER_LIST"

# Never present a partial catalog or replace a good one after an error.
for mode in offline interrupted empty malformed option; do
	: > "$workdir/calls"
	case "$mode" in
	empty) : > "$workdir/input" ;;
	malformed) echo "missing fields" > "$workdir/input" ;;
	option) printf '%s\t1\ttest\t-\n' '--flag' > "$workdir/input" ;;
	esac
	if network_catalog 2>"$workdir/error"; then
		echo "Unexpected success for $mode" >&2
		exit 1
	fi
	[ -s "$workdir/error" ]
	if [ "$mode" = offline ]; then
		[ "$(cat "$workdir/calls")" = index ]
	fi
	cmp "$workdir/catalog.ok" "$CATALOG"
	cmp "$workdir/installer.ok" "$INSTALLER_LIST"
done

mode=online
printf 'other\t1\tSearch only\t-\n' > "$workdir/input"
network_catalog
[ -s "$CATALOG" ] && [ ! -s "$INSTALLER_LIST" ] || exit 1
echo "Network catalog tests passed"
