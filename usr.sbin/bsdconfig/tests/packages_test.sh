#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Run with /bin/sh on MidnightBSD. Never change the host package database.

set -e
src=$(dirname "$0")/../share/packages
work=$(mktemp -d -t bsdconfig-test)
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
export PKG_DB="$work/index.db"
# Load the checkout's package functions without initializing a terminal.
f_include() { :; }
f_dprintf() { :; }
f_show_info() { :; }
f_dialog_noyes() { return 0; }
DIALOG=true
SUCCESS=0 FAILURE=1 nonInteractive=1
for file in musthavepkg index packages; do
	sed -e '/^\. .*common.subr/d' -e '/^f_include /d' \
	    "$src/$file.subr" > "$work/$file.subr"
	. "$work/$file.subr"
done

mport()
{
	case "$*" in
	-h) return 1 ;;
	esac
	printf '%s\n' "$*" >> "$work/calls"
	[ "$*" != 'delete -y orphan' ] || return 7
}

sqlite3 "$PKG_DB" "CREATE TABLE packages(pkg, version, comment, type);
    INSERT INTO packages VALUES ('demo','2','Two'||char(9)||'words',0),
    ('other','1','',0), ('base','1','Hidden',1);"
f_package_catalog > "$work/catalog"
printf 'demo\t2\tTwo words\t-\nother\t1\tother\t-\n' > "$work/expected"
cmp "$work/expected" "$work/catalog"
sqlite3 "$PKG_DB" "CREATE TABLE package_categories(pkg, version, category,
    PRIMARY KEY(pkg,version,category));
    INSERT INTO package_categories VALUES ('demo','2','editors'),
    ('demo','2','devel'),('demo','1','old');"
f_package_catalog > "$work/catalog"
printf 'demo\t2\tTwo words\tdevel\ndemo\t2\tTwo words\teditors\nother\t1\tother\t-\n' > "$work/expected"
cmp "$work/expected" "$work/catalog"

printf 'demo\t1\norphan\t3\n' > "$work/installed"
: > "$work/pending"
f_package_view "$work" installed
grep -q '^orphan' "$work/view"
f_package_view "$work" all
[ "$(wc -l < "$work/view")" -eq 2 ]
f_package_view "$work" search WORD
grep -Fq '[installed 1] 2 Two words' "$work/view"
f_package_view "$work" category editors
[ "$(wc -l < "$work/view")" -eq 1 ]
printf '%s\t1\tbad\t-\n' '--file' >> "$work/catalog"
if f_package_view "$work" all; then exit 1; fi
f_package_select "$work" demo reinstall
f_package_select "$work" demo clear
[ ! -s "$work/pending" ]
f_package_select "$work" other install
f_package_select "$work" demo reinstall
f_package_select "$work" orphan delete
if f_package_apply "$work"; then exit 1; fi
printf 'orphan\tdelete\n' > "$work/expected"
cmp "$work/expected" "$work/pending"
if f_package_add '-flag'; then exit 1; fi
printf 'install -y other\n-f install -y demo\ndelete -y orphan\n' > "$work/expected"
cmp "$work/expected" "$work/calls"
echo 'Package tests passed'
