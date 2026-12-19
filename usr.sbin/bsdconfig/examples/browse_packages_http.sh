#!/bin/sh
# Refresh the mport repository before browsing packages.
[ "$_SCRIPT_SUBR" ] || . /usr/share/bsdconfig/script.subr || exit 1
mport index || exit 1
configPackages
