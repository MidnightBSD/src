#!/bin/sh

# SPDX-License-Identifier: BSD-2-Clause
#
#  Copyright (c) 2009 Douglas Barton
#  All rights reserved.
#
#  Redistribution and use in source and binary forms, with or without
#  modification, are permitted provided that the following conditions
#  are met:
#  1. Redistributions of source code must retain the above copyright
#     notice, this list of conditions and the following disclaimer.
#  2. Redistributions in binary form must reproduce the above copyright
#     notice, this list of conditions and the following disclaimer in the
#     documentation and/or other materials provided with the distribution.
#
#  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
#  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
#  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
#  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
#  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
#  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
#  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
#  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
#  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
#  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
#  SUCH DAMAGE.

. /etc/rc.subr
load_rc_config 'XXX'

PROWLCTL=/sbin/prowlctl
PROWL_SOCK=/var/run/prowld/prowld.sock

prowl_available () {
	# prowld runs rc.shutdown without answering prowlctl.  prowlctl cannot
	# pass -E variables to the script, and rc.subr uses -E to start a
	# service inside its service jail, where prowld's socket is visible
	# too: run the script directly then.
	[ -z "${PROWLD_RUNDOWN}" ] && [ -z "${JAIL}" ] && [ -z "${VARS}" ] && [ -x "${PROWLCTL}" ] && [ -S "${PROWL_SOCK}" ]
}

usage () {
	echo ''
	echo 'Usage:'
	echo "${0##*/} [-j <jail name or id>] -e"
	echo "${0##*/} [-j <jail name or id>] -R"
	echo "${0##*/} [-j <jail name or id>] [-v] -l | -r"
	echo "${0##*/} [-j <jail name or id>] [-v] [-E var=value] <rc.d script> start|stop|etc."
	echo "${0##*/} -h"
	echo ''
	echo "-j		Perform actions within the named jail"
	echo "-E n=val	Set variable n to val before executing the rc.d script"
	echo '-e		Show services that are enabled'
	echo "-R		Stop and start enabled $local_startup services"
	echo "-l		List all scripts in /etc/rc.d and $local_startup"
	echo '-r		Show the results of boot time rcorder'
	echo '-v		Verbose'
	echo ''
}

while getopts 'j:E:ehlrRv' COMMAND_LINE_ARGUMENT ; do
	case "${COMMAND_LINE_ARGUMENT}" in
	j)	JAIL="${OPTARG}" ;;
	E)	VARS="${VARS} ${OPTARG}" ;;
	e)	ENABLED=eopt ;;
	h)	usage ; exit 0 ;;
	l)	LIST=lopt ;;
	r)	RCORDER=ropt ;;
	R)	RESTART=Ropt ;;
	v)	VERBOSE=vopt ;;
	*)	usage ; exit 1 ;;
	esac
done
shift $(( $OPTIND - 1 ))

if [ -n "${JAIL}" ]; then
	# We need to rebuild the command line before passing it on.
	# We do not send the -j argument into the jail.
	args=""
	[ -n "${ENABLED}" ] && args="${args} -e"
	[ -n "${LIST}" ] && args="${args} -l"
	[ -n "${RCORDER}" ] && args="${args} -r"
	[ -n "${RESTART}" ] && args="${args} -R"
	[ -n "${VERBOSE}" ] && args="${args} -v"
	for var in ${VARS}; do
		args="${args} -E ${var}"
	done

	# Call jexec(8) with the rebuild args and any positional args that
	# were left in $@
	/usr/sbin/jexec -l "${JAIL}" /usr/sbin/service $args "$@"
	exit $?
fi

if [ -n "$RESTART" ]; then
	skip="-s nostart"
	if [ `/sbin/sysctl -n security.jail.jailed` -eq 1 ]; then
		skip="$skip -s nojail"
	fi
	[ -n "$local_startup" ] && find_local_scripts_new
	files=`rcorder ${skip} ${local_rc} 2>/dev/null`

	for file in `reverse_list ${files}`; do
		name=$(sed -n 's/^name=["'"'"']\{0,1\}\([A-Za-z_][A-Za-z0-9_]*\)["'"'"']\{0,1\}[[:space:]]*$/\1/p' "$file" | head -1)
		rcvar=$(sed -n 's/^rcvar=["'"'"']\{0,1\}\([A-Za-z_][A-Za-z0-9_]*\)["'"'"']\{0,1\}[[:space:]]*$/\1/p' "$file" | head -1)
		if [ -n "$rcvar" ]; then
			load_rc_config_var ${name} ${rcvar}
			checkyesno $rcvar 2>/dev/null && run_rc_script ${file} stop
		fi
	done
	for file in $files; do
		rcvar=$(sed -n 's/^rcvar=["'"'"']\{0,1\}\([A-Za-z_][A-Za-z0-9_]*\)["'"'"']\{0,1\}[[:space:]]*$/\1/p' "$file" | head -1)
		if [ -n "$rcvar" ]; then
			checkyesno $rcvar 2>/dev/null && run_rc_script ${file} start
		fi
	done

	exit 0
fi

if [ -n "$ENABLED" -o -n "$RCORDER" ]; then
	# Copied from /etc/rc
	skip="-s nostart"
	if [ `/sbin/sysctl -n security.jail.jailed` -eq 1 ]; then
		skip="$skip -s nojail"
	fi
	[ -n "$local_startup" ] && find_local_scripts_new
	files=`rcorder ${skip} /etc/rc.d/* ${local_rc} 2>/dev/null`
fi

if [ -n "$ENABLED" ]; then
	if prowl_available; then
		${PROWLCTL} list --enabled
		exit 0
	fi
	for file in $files; do
		name=$(sed -n 's/^name=["'"'"']\{0,1\}\([A-Za-z_][A-Za-z0-9_]*\)["'"'"']\{0,1\}[[:space:]]*$/\1/p' "$file" | head -1)
		rcvar=$(sed -n 's/^rcvar=["'"'"']\{0,1\}\([A-Za-z_][A-Za-z0-9_]*\)["'"'"']\{0,1\}[[:space:]]*$/\1/p' "$file" | head -1)
		if [ -n "$rcvar" ]; then
			load_rc_config_var ${name} ${rcvar}
			checkyesno $rcvar 2>/dev/null && echo $file
		fi
	done
	exit 0
fi

if [ -n "$LIST" ]; then
	if prowl_available; then
		${PROWLCTL} list
		exit 0
	fi
	for dir in /etc/rc.d $local_startup; do
		[ -n "$VERBOSE" ] && echo "From ${dir}:"
		[ -d ${dir} ] && /bin/ls -1 ${dir}
	done
	exit 0
fi

if [ -n "$RCORDER" ]; then
	for file in $files; do
		echo $file
		if [ -n "$VERBOSE" ]; then
			case "$file" in
			*/${early_late_divider})
				echo '========= Early/Late Divider =========' ;;
			esac
		fi
	done
	exit 0
fi

if [ $# -gt 0 ]; then
	script=$1
	shift
else
	usage
	exit 1
fi

# Hand the standard rc verbs to prowld.  Anything else (arguments that
# devd passes to scripts such as power_profile, extra_commands, ...) is for
# the rc.d script itself, which prowlctl does not know.  The same goes
# for a verb that carries extra arguments (devd's "quietstart '?...'").
if prowl_available && [ $# -eq 1 ]; then
	case "$1" in
	start|stop|restart|reload|status|\
	faststart|faststop|fastrestart|fastreload|faststatus|\
	quietstart|quietstop|quietrestart|quietreload|quietstatus|\
	forcestart|forcestop|forcerestart|forcereload|forcestatus|\
	onestart|onestop|onerestart|onereload|onestatus)
		if ${PROWLCTL} status "${script}" > /dev/null 2>&1; then
			exec ${PROWLCTL} "$@" "${script}"
		fi
		;;
	esac
fi

cd /
for dir in /etc/rc.d $local_startup; do
	if [ -x "$dir/$script" ]; then
		[ -n "$VERBOSE" ] && echo "$script is located in $dir"
		exec env -i HOME=/ PATH=/sbin:/bin:/usr/sbin:/usr/bin ${VARS} "$dir/$script" "$@"
	fi
done

# If the script was not found
echo "$script does not exist in /etc/rc.d or the local startup"
echo "directories (${local_startup}), or is not executable"
exit 1
