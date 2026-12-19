#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Run the installer with simulated interfaces and dialogs, without touching
# live network configuration or the host resolver.
set -eu
netconfig=$(dirname "$0")/../scripts/netconfig
work=$(mktemp -d -t netconfig-dns)
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
export PATH="$work:/usr/bin:/bin" BSDINSTALL_TMPETC="$work"

cat > "$work/ifconfig" <<'SH'
#!/bin/sh
[ "$1" = -l ] && echo em0
SH
cat > "$work/sysctl" <<'SH'
#!/bin/sh
case "$1" in
-n) echo Ethernet ;;
-N) exit 0 ;;
esac
SH
cat > "$work/bsdinstall" <<'SH'
#!/bin/sh
case "$1" in
netconfig_ipv4|netconfig_ipv6) echo "$1" >> "$BSDINSTALL_TMPETC/events" ;;
*) exit 1 ;;
esac
SH
cat > "$work/dialog" <<'SH'
#!/bin/sh
log=$BSDINSTALL_TMPETC/events
case "$*" in
*"select a network interface"*) printf em0 >&2 ;;
*"configure IPv4"*) exit "$v4" ;;
*"configure IPv6"*) exit "$v6" ;;
*"Select a DNS provider"*)
	echo provider >> "$log"
	case " $* " in
	*" --no-shadow "*) echo no-shadow >> "$log" ;;
	esac
	case "$choice" in
	cancel) exit 1 ;;
	escape) exit 255 ;;
	error) echo 'window failure' >&2; exit "${DIALOG_ERROR:-255}" ;;
	*) printf '%s' "$choice" >&2 ;;
	esac ;;
*"--msgbox"*) echo warning >> "$log" ;;
*"--mixedform"*)
	echo form >> "$log"
	printf '\nNameserver\n' >&2
	while [ "$#" -gt 0 ]; do
		case "$1" in
		IPv[46]' DNS #'?) printf '%s\n' "$4" >&2 ;;
		esac
		shift
	done ;;
*) exit 2 ;;
esac
SH
chmod +x "$work"/ifconfig "$work"/sysctl "$work"/bsdinstall "$work"/dialog
unset DIALOG_ERROR
run()
{
	: > "$work/events"
	printf 'nameserver 192.0.2.1\n' > "$work/resolv.conf"
	choice=$1 v4=$2 v6=$3 sh "$netconfig" 2>"$work/log"
	grep -qx provider "$work/events"
	grep -qx no-shadow "$work/events"
	grep -qx form "$work/events"
}
run Cloudflare 0 1
grep -qx 'nameserver 1.1.1.1' "$work/resolv.conf"
grep -qx 'nameserver 1.0.0.1' "$work/resolv.conf"
run Google 1 0
grep -qx 'nameserver 2001:4860:4860::8888' "$work/resolv.conf"
run OpenDNS 0 0
grep -qx 'nameserver 208.67.222.222' "$work/resolv.conf"
grep -qx 'nameserver 2620:0:ccc::2' "$work/resolv.conf"
for selection in Manual cancel escape error; do
	run "$selection" 0 1
	grep -qx 'nameserver 192.0.2.1' "$work/resolv.conf"
	if [ "$selection" = error ]; then
		grep -qx warning "$work/events"
		grep -q 'window failure' "$work/log"
	elif grep -qx warning "$work/events"; then
		exit 1
	fi
done
echo 'DNS selection tests passed'
