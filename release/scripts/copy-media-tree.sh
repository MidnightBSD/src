#!/bin/sh
#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copy an installer tree for a single media builder, preserving metadata
# and hard links without sharing inodes with the common staging tree.

set -eu

if [ "$#" -ne 2 ]; then
	echo "usage: $0 source destination" >&2
	exit 1
fi

source=$1
dest=$2
# Only replace the directories created by the release Makefile.
case "$source:$dest" in
disc1:disc1-disc1|disc1:disc1-memstick|\
bootonly:bootonly-bootonly|bootonly:bootonly-memstick)
	;;
*)
	echo "copy-media-tree: invalid staging directories" >&2
	exit 1
	;;
esac

[ -d "$source" ] && [ ! -L "$dest" ] || exit 1
workdir=$(mktemp -d "$dest.XXXXXX")
writer=
cleanup()
{
	if [ -n "$writer" ]; then
		kill "$writer" 2>/dev/null || :
		wait "$writer" || :
	fi
	if [ -d "$workdir/root" ]; then
		chflags -R noschg "$workdir/root" || :
	fi
	rm -rf "$workdir"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

mkdir "$workdir/root"
# A FIFO allows both tar exit statuses to be checked without a temporary
# archive on disk or relying on non-portable shell pipeline options.
mkfifo "$workdir/archive"
tar -cf - -C "$source" . > "$workdir/archive" &
writer=$!
tar -xpf - -C "$workdir/root" < "$workdir/archive"
if wait "$writer"; then
	writer=
else
	writer=
	exit 1
fi

if [ -d "$dest" ]; then
	chflags -R noschg "$dest"
	rm -rf "$dest"
fi
mv "$workdir/root" "$dest"
# tar restores directory timestamps from the source tree.
touch "$dest"
