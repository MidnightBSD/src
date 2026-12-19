#!/bin/sh
#
# This sample installs a short list of packages from the mport repository.
#
[ "$_SCRIPT_SUBR" ] || . /usr/share/bsdconfig/script.subr || exit 1
nonInteractive=1
for package in wget bash rsync; do
	packageAdd || exit 1
done
