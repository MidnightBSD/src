#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Run the package menu and final configuration in scratch directories.
set -eu
scripts="$(dirname "$0")/../scripts"
work=$(mktemp -d -t installer-packages)
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
export PATH="$work:/usr/bin:/bin:/usr/sbin:/sbin" DIALOG="$work/dialog"
unset debugFile
cp "$scripts"/package-*.subr "$work/"
sed -e 's|^MEDIA_DIR=/packages|MEDIA_DIR=$fixture/media|' \
    -e 's|/usr/sbin/mport |fake_mport |' "$scripts/packages" > "$work/packages"

cat > "$work/dialog" <<'SH'
#!/bin/sh
echo "$*" >> "$fixture/dialogs"
case "$*" in
*--infobox*|*--msgbox*|*--textbox*) exit 0 ;;
esac
read -r reply < "$fixture/answers" || { touch "$fixture/unexpected"; exit 1; }
sed -i '' '1d' "$fixture/answers"
case "$reply" in
Yes) exit 0 ;;
No|Cancel) exit 1 ;;
*) printf '%s' "$reply" >&2 ;;
esac
SH
cat > "$work/fake_mport" <<'SH'
#!/bin/sh
set -eu
[ "$1" = -c ] && [ "$2" = "$BSDINSTALL_CHROOT" ] && [ "$MPORT_GUI" = 1 ] ||
    exit 1
shift 2
echo "$*" >> "$fixture/calls"
case "$*" in
'config set mirror_region uk') exit 0 ;;
index) [ ! -e "$fixture/offline" ] ;;
'-U catalog') cat "$fixture/repository" ;;
'-U info -e '*) test -f "$fixture/installed/$4" ;;
'-U install -y '*)
	[ ! -e "$fixture/fail-$4" ] || exit 1
	touch "$fixture/installed/$4"
	if [ "$4" = midnightbsd-desktop ]; then
		touch "$fixture/installed/midnight-wm"
	fi ;;
*) exit 1 ;;
esac
SH
cat > "$work/bsdinstall" <<'SH'
#!/bin/sh
[ "$1" = netconfig ] || exit 1
echo network >> "$fixture/calls"
mv "$fixture/offline" "$fixture/online"
SH
for tool in chroot df; do
	printf '#!/bin/sh\nexit 1\n' > "$work/$tool"
done
chmod +x "$work"/dialog "$work"/fake_mport "$work"/bsdinstall "$work"/chroot "$work"/df
fixture_init()
{
	export fixture="$work/$1"
	export BSDINSTALL_CHROOT="$fixture/root" BSDINSTALL_TMPETC="$fixture/etc" BSDINSTALL_TMPBOOT="$fixture/boot"
	localbin="$BSDINSTALL_CHROOT/usr/local/bin"
	services="$BSDINSTALL_CHROOT/usr/local/etc/rc.d"
	mkdir -p "$fixture/installed" "$BSDINSTALL_TMPETC" "$BSDINSTALL_TMPBOOT" \
	    "$BSDINSTALL_CHROOT/etc" "$BSDINSTALL_CHROOT/boot" "$localbin" "$services"
	touch "$BSDINSTALL_CHROOT/etc/sysctl.conf" "$BSDINSTALL_TMPETC/sysctl.conf.test" \
	    "$BSDINSTALL_TMPBOOT/loader.conf.test" "$fixture/calls"
	echo 'nameserver 192.0.2.1' > "$BSDINSTALL_TMPETC/resolv.conf"
	echo 'sshd_enable="YES"' > "$BSDINSTALL_TMPETC/rc.conf.services"
	touch "$localbin/midnight-wm" "$localbin/gnome-session" "$services/dbus" \
	    "$services/mlogind" "$services/gdm"
	chmod +x "$localbin"/* "$services"/*
	printf 'midnightbsd-desktop\t1\tDesktop\tcore\nmidnight-wm\t1\tWorkspace\tx11\ngnome\t1\tGNOME\tx11\n' > "$fixture/repository"
}
run_menu()
{
	printf '%s\n' "$@" > "$fixture/answers"
	sh "$work/packages"
	test ! -s "$fixture/answers"
	test ! -e "$fixture/unexpected"
}
check_config()
{
	sh "$scripts/config"
	etc="$BSDINSTALL_CHROOT/etc"
	for marker in desktop mirror; do
		test -f "$etc/bsdinstall-$marker"
		test ! -s "$etc/bsdinstall-$marker"
	done
	grep -qx 'sshd_enable="YES"' "$etc/rc.conf"
	grep -qx 'dbus_enable="YES"' "$etc/rc.conf"
	grep -qx "$1" "$etc/rc.conf"
	session="$BSDINSTALL_CHROOT/usr/local/etc/X11/xinit/xinitrc.d/default-session.sh"
	test -x "$session"
	grep -qx "DEFAULT_SESSION=\"$2\"" "$session"
	test ! -e "$etc/fbreceipt"
}

fixture_init dvd
mkdir "$fixture/media"
touch "$fixture/media/index.db" "$fixture/media/desktop.mport"
printf 'midnightbsd-desktop\t1\tDesktop\ton\n' > "$fixture/media/installer.tsv"
printf 'midnightbsd-desktop\t1\tDesktop\tdesktop.mport\n' > "$fixture/media/catalog.tsv"
run_menu uk Curated midnightbsd-desktop midnight Yes Done
test ! -e "$BSDINSTALL_CHROOT/etc/resolv.conf"
if grep -Eq '^index$|install -y midnight-wm' "$fixture/calls"; then exit 1; fi
check_config 'mlogind_enable="YES"' midnight-wm

fixture_init network
touch "$fixture/offline"
run_menu Yes uk Retry Network Search desktop midnightbsd-desktop gnome Yes Done
cmp "$BSDINSTALL_TMPETC/resolv.conf" "$BSDINSTALL_CHROOT/etc/resolv.conf"
grep -qx network "$fixture/calls"
grep -qx -- '-U install -y gnome' "$fixture/calls"
check_config 'gdm_enable="YES"' gnome-session
if grep -q 'mlogind_enable' "$etc/rc.conf"; then exit 1; fi

fixture_init manual
run_menu Yes uk Curated midnightbsd-desktop midnight No Done
check_config 'mlogind_enable="NO"' midnight-wm

# A failed session write must leave desktop setup available at first boot.
fixture_init config_failure
run_menu Yes uk Curated midnightbsd-desktop midnight Yes Done
touch "$BSDINSTALL_CHROOT/usr/local/etc/X11"
if sh "$scripts/config" 2> "$fixture/config-error"; then exit 1; fi
grep -q X11 "$fixture/config-error"
test ! -e "$BSDINSTALL_CHROOT/etc/bsdinstall-desktop"

fixture_init skip
run_menu No
test ! -s "$fixture/calls"
touch "$fixture/offline"
run_menu Yes Cancel Skip
test ! -e "$BSDINSTALL_TMPETC/.bsdinstall-mirror"

fixture_init failure
touch "$fixture/fail-gnome"
run_menu Yes uk Curated midnightbsd-desktop gnome Yes Done
test ! -e "$BSDINSTALL_TMPETC/.bsdinstall-desktop"
test ! -e "$BSDINSTALL_TMPETC/rc.conf.desktop"
run_menu Yes Desktop Cancel Done
test ! -e "$BSDINSTALL_TMPETC/.bsdinstall-desktop"
echo 'Installer package tests passed'
