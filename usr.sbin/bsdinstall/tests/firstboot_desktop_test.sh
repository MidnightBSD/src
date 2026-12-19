#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Exercise firstboot's installer handoff without booting or changing the host.
set -eu
src="$(dirname "$0")/../../../libexec/rc/rc.d/firstboot"
work=$(mktemp -d -t firstboot-desktop)
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

# Redirect absolute paths to the fixture and replace rc command dispatch.
sed -e '/^\. \/etc\/rc.subr/d' -e '/^load_rc_config /,$d' \
    -e 's|/etc/|$root/etc/|g' -e 's|/usr/|$root/usr/|g' \
    -e 's|/sbin/ipfw|$root/sbin/ipfw|g' "$src" > "$work/firstboot"
cat >> "$work/firstboot" <<'SH'
firstboot_interactive() { return 0; }
firstboot_timeout=2
uname() { echo amd64; }
install_pkg() { echo "install $1"; }
set_default_session() { echo "session $1"; }
run_step()
{
	shift
	case "$1" in
	touch|/bin/rm) "$@" ;;
	*) echo "${1##*/} $2 ${3-} ${4-} ${5-}" ;;
	esac
}
firstboot_start
SH

fixture()
{
	export root="$work/$1"
	mkdir -p "$root/etc" "$root/usr/local/bin"
	touch "$root/usr/local/bin/xconfig"
}
run()
{
	printf '%s\n' "$@" | sh "$work/firstboot" > "$root/out"
	grep -q 'want parental controls enabled' "$root/out"
	grep -q 'report your install' "$root/out"
	grep -q 'install Ravenports' "$root/out"
	test -f "$root/etc/fbreceipt"
}
absent()
{
	if grep -q "$1" "$root/out"; then
		echo "Unexpected '$1' in $root/out" >&2
		exit 1
	fi
}

fixture both
touch "$root/etc/bsdinstall-mirror" "$root/etc/bsdinstall-desktop"
if grep -q '^fb_read()' "$src"; then
	# EOF while asking an unrelated question must leave both markers intact.
	sh "$work/firstboot" </dev/null > "$root/out"
	test ! -e "$root/etc/fbreceipt"
	test -f "$root/etc/bsdinstall-mirror"
	test -f "$root/etc/bsdinstall-desktop"
fi
run no no no
absent 'preferred package mirror'
absent 'mport config'
absent 'enable a graphical environment'
absent 'Available desktops'
absent '^install '
absent 'mlogind_enable'
grep -q '^xconfig auto' "$root/out"
test ! -e "$root/etc/bsdinstall-mirror"
test ! -e "$root/etc/bsdinstall-desktop"
sh "$work/firstboot" </dev/null > "$root/out"
test ! -s "$root/out"

fixture desktop
touch "$root/etc/bsdinstall-desktop"
run uk no no no
grep -q 'mport config set mirror_region uk' "$root/out"
absent 'enable a graphical environment'
grep -q '^xconfig auto' "$root/out"

fixture mirror
touch "$root/etc/bsdinstall-mirror"
run no no no yes xfce
absent 'preferred package mirror'
grep -q 'enable a graphical environment' "$root/out"
grep -qx 'install midnightbsd-desktop' "$root/out"
grep -qx 'session startxfce4' "$root/out"
grep -q '^xconfig auto' "$root/out"

fixture unconfigured
touch "$root/usr/local/bin/midnight-wm"
run jp no no no no
grep -q 'preferred package mirror' "$root/out"
grep -q 'enable a graphical environment' "$root/out"
absent '^xconfig auto'

fixture invalid
ln -s "$root/usr/local/bin/xconfig" "$root/etc/bsdinstall-desktop"
echo incomplete > "$root/etc/bsdinstall-mirror"
run us no no no no
grep -q 'preferred package mirror' "$root/out"
grep -q 'enable a graphical environment' "$root/out"
test -L "$root/etc/bsdinstall-desktop"
test -s "$root/etc/bsdinstall-mirror"
echo 'Firstboot desktop tests passed'
