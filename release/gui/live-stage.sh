#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
#
# Install the desktop into a separate, native live root.  Bundles in
# /packages remain available for offline installation into the target.
set -eu
set -f

here=$(dirname "$0")
root=$(realpath "${ROOTDIR:?missing live staging directory}")
[ "$root" != / ] && [ -x "$root/usr/sbin/mport" ] &&
    [ -f "$root/usr/midnightbsd-dist/base.txz" ] &&
    [ -f "$root/usr/midnightbsd-dist/kernel.txz" ] &&
    [ -f "$root/etc/rc.local" ] && [ ! -e "$root/etc/midnightbsd-live" ] ||
    { echo "Expected a fresh live release tree" >&2; exit 1; }
case "${LIVE_PYTHON_ABI:=312}" in
3[0-9][0-9]) ;;
*) echo "Invalid LIVE_PYTHON_ABI" >&2; exit 1 ;;
esac

# Use exactly the same hash and dependency checks as DVD media.  Don't
# expose build-only choices as recommended applications in the installer.
desktop="xorg xinit xauth xf86-video-scfb xf86-video-vesa dbus midnight-wm
mterm gtk3 librsvg2-rust adwaita-icon-theme dejavu python3 py${LIVE_PYTHON_ABI}-pygobject"
: "${DVD_PACKAGE_ROOTS:?missing installer package list}"
DVD_PACKAGE_ROOTS="$DVD_PACKAGE_ROOTS $desktop" sh "$here/../scripts/pkg-stage.sh" --live
awk -F '\t' -v roots="$DVD_PACKAGE_ROOTS" '
    BEGIN { n = split(roots, list, " ")
        for (i = 1; i <= n; i++) wanted[list[i]] = 1 }
    $1 in wanted && !seen[$1]++
' "$root/packages/installer.tsv" > "$root/packages/installer.new"
mv "$root/packages/installer.new" "$root/packages/installer.tsv"

# Run the staged mport with target libraries and no host environment.
# Package scripts need /dev/null and randomness. Never image a devfs mount.
mount -t devfs devfs "$root/dev"
trap 'umount "$root/dev"' EXIT
trap 'exit 1' HUP INT TERM
in_live()
{
	chroot "$root" /usr/bin/env -i HOME=/root MPORT_GUI=1 \
	    PATH=/sbin:/bin:/usr/sbin:/usr/bin:/usr/local/sbin:/usr/local/bin \
	    "$@"
}

mkdir -p "$root/var/db/mport"
install -m 0644 "$root/packages/index.db" "$root/var/db/mport/index.db"
for package in $desktop; do
	in_live /usr/sbin/mport -U info -e "$package" >/dev/null 2>&1 ||
	    in_live /usr/sbin/mport -U install -y "$package"
	in_live /usr/sbin/mport -U info -e "$package"
done

# Check the Python selected by /usr/local/bin/python3, not the build
# host's interpreter.  In particular the PyGObject ABI must match it.
in_live /sbin/ldconfig -m /usr/local/lib
in_live /usr/local/bin/python3 -I -B -c 'import gi
gi.require_version("Gtk", "3.0")
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import Gtk, GdkPixbuf
if not any(fmt.get_name() == "svg" for fmt in GdkPixbuf.Pixbuf.get_formats()):
    raise SystemExit("Missing SVG loader")'
for program in X startx xauth dbus-run-session midnightbsd-session midnight-wm mterm; do
	[ -x "$root/usr/local/bin/$program" ] ||
	    { echo "Missing live program: $program" >&2; exit 1; }
done
umount "$root/dev"
trap - EXIT HUP INT TERM

# Keep the base rc.local for serial consoles, unattended installations,
# X startup failures, and users who log out of the desktop.
install -m 0644 "$here/../rc.local" "$root/etc/rc.local.cli"
install -m 0644 "$here/live-rc" "$root/etc/rc.local"
touch "$root/etc/midnightbsd-live" "$root/etc/fbreceipt"
cat >> "$root/etc/rc.conf" <<'CONF'
hostname="midnightbsd-live"
root_rw_mount="NO"
gptboot_enable="NO"
sshd_enable="NO"
inetd_enable="NO"
syslogd_flags="-ss"
tmpsize="512m"
varsize="256m"
CONF
