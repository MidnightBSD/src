#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Exercise real catalog staging and dispatch with no mounts, installs or X server.
set -eu
here=$(dirname "$(realpath "$0")")
work=$(mktemp -d -t live-image)
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

export ROOTDIR="$work/root" MPORT_REPOSITORY="$work/repo" DVD_PACKAGE_ROOTS="midnightbsd-desktop"
export LIVE_PYTHON_ABI=312
mkdir -p "$ROOTDIR/usr/local/bin" "$ROOTDIR/usr/sbin" "$ROOTDIR/etc" \
    "$ROOTDIR/dev" "$ROOTDIR/usr/midnightbsd-dist" "$MPORT_REPOSITORY" "$work/bin"
touch "$ROOTDIR/etc/rc.local" "$ROOTDIR/usr/midnightbsd-dist/base.txz" \
    "$ROOTDIR/usr/midnightbsd-dist/kernel.txz"
for entry in X startx xauth dbus-run-session midnightbsd-session midnight-wm mterm; do
	ln -s /usr/bin/true "$ROOTDIR/usr/local/bin/$entry"
done
ln -s /usr/bin/true "$ROOTDIR/usr/sbin/mport"

db="$MPORT_REPOSITORY/index.db"
sqlite3 "$db" 'CREATE TABLE packages(pkg,version,comment,bundlefile,hash,type);
    CREATE TABLE depends(pkg,version,d_pkg,d_version);'
for pkg in midnightbsd-desktop xorg xinit xauth xf86-video-scfb xf86-video-vesa \
    dbus midnight-wm mterm gtk3 librsvg2-rust adwaita-icon-theme dejavu python3 py312-pygobject; do
	echo "$pkg" > "$MPORT_REPOSITORY/$pkg.mport"
	hash=$(sha256 -q "$MPORT_REPOSITORY/$pkg.mport")
	sqlite3 "$db" "INSERT INTO packages VALUES ('$pkg','1','Test','$pkg.mport','$hash',0);"
done

# The 4.1 repository carries a few unrelated multiversion ports.
sqlite3 "$db" "INSERT INTO packages VALUES ('other','1','Test','a.mport','',0),
    ('other','2','Test','b.mport','',0);"
if sh "$here/../scripts/pkg-stage.sh" 2>"$work/dvd-error"; then exit 1; fi
grep -q 'multiple entries' "$work/dvd-error"
sqlite3 "$db" "INSERT INTO depends VALUES ('midnightbsd-desktop','1','other','1');"
if sh "$here/../scripts/pkg-stage.sh" --live 2>"$work/live-error"; then exit 1; fi
grep -q 'dependency.*other' "$work/live-error"
sqlite3 "$db" "DELETE FROM depends WHERE pkg='midnightbsd-desktop';"

cat > "$work/bin/mount" <<'SH'
#!/bin/sh
[ "$*" = "-t devfs devfs $ROOTDIR/dev" ] && touch "$ROOTDIR/mounted"
SH
cat > "$work/bin/umount" <<'SH'
#!/bin/sh
[ "$*" = "$ROOTDIR/dev" ] && mv "$ROOTDIR/mounted" "$ROOTDIR/unmounted"
SH
cat > "$work/bin/chroot" <<'SH'
#!/bin/sh
[ "$1" = "$ROOTDIR" ] && [ -f "$ROOTDIR/mounted" ] || exit 1
shift 6
case "$*" in
"/usr/sbin/mport -U info -e "*) test -f "$ROOTDIR/installed-$5" ;;
"/usr/sbin/mport -U install -y "*) touch "$ROOTDIR/installed-$5" ;;
"/sbin/ldconfig -m /usr/local/lib") ;;
"/usr/local/bin/python3 -I -B -c "*) [ -z "${FAIL_GTK:-}" ] ;;
*) echo "Unexpected command $*" >&2; exit 1 ;;
esac
SH
chmod +x "$work/bin/"*
export PATH="$work/bin:$PATH"
FAIL_GTK=yes sh "$here/live-stage.sh" && exit 1
test -f "$ROOTDIR/unmounted"
test ! -f "$ROOTDIR/etc/midnightbsd-live"
sh "$here/live-stage.sh"
test ! -e "$ROOTDIR/mounted"
test -f "$ROOTDIR/etc/midnightbsd-live"
if grep -q '^other' "$ROOTDIR/packages/catalog.tsv"; then exit 1; fi
grep -qx 'sshd_enable="NO"' "$ROOTDIR/etc/rc.conf"
grep -qx 'inetd_enable="NO"' "$ROOTDIR/etc/rc.conf"
test -f "$ROOTDIR/installed-midnight-wm"
test -f "$ROOTDIR/installed-py312-pygobject"
test ! -f "$ROOTDIR/installed-midnightbsd-desktop"
test -f "$ROOTDIR/packages/midnightbsd-desktop.mport"
test "$(cut -f1 "$ROOTDIR/packages/installer.tsv")" = midnightbsd-desktop
cmp "$here/../rc.local" "$ROOTDIR/etc/rc.local.cli"

# Redirect absolute paths to this fixture so a failure cannot start X.
sed -e "s|/tmp/|$work/|g" -e "s|/etc/|$ROOTDIR/etc/|g" \
    -e "s|PATH=/sbin|PATH=$work/bin:/sbin|" "$ROOTDIR/etc/rc.local" > "$work/rc"
echo 'echo CLI' > "$ROOTDIR/etc/rc.local.cli"
cat > "$work/bin/startx" <<'SH'
#!/bin/sh
test -L "$HOME/.config/autostart/midnightbsd-install.desktop" || exit 1
test -d "$XDG_RUNTIME_DIR" || exit 1
echo "$*"
SH
printf '#!/bin/sh\nexit 0\n' > "$work/bin/service"
printf '#!/bin/sh\nexit "${SERIAL:-0}"\n' > "$work/bin/kbdcontrol"
chmod +x "$work/bin/"*
sh "$work/rc" > "$work/result"
grep -qx '/usr/local/bin/midnightbsd-session -- -nolisten tcp' "$work/result"
test "$(tail -1 "$work/result")" = CLI
test "$(SERIAL=1 sh "$work/rc")" = CLI
touch "$ROOTDIR/etc/installerconfig"
test "$(sh "$work/rc")" = CLI
echo 'Live image tests passed'
