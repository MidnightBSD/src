#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
#
# Build an offline mport system catalog from the output of stageworld and
# stagekernel. Each profile line lists a package group followed by the names
# of its required groups. Dependencies must precede the packages that use them.
set -eu

usage()
{
	echo "usage: $0 world-stage kernel-stage|- profile release arch version key output" >&2
	exit 1
}

die()
{
	echo "create-system-repo: $*" >&2
	exit 1
}

[ "$#" -eq 8 ] || usage
world=$(cd "$1" && pwd -P)
kernel=$2
profile=$3
release=$4
arch=$5
version=$6
key=$7
output=$8
builder=${MPORT_CREATE:-mport.create}
abi_file=${ABI_FILE:-$world/usr/bin/uname}
scriptdir=$(dirname "$0")
export LC_ALL=C

[ -r "$world/METALOG" ] || die "missing world METALOG"
[ -r "$abi_file" ] || die "missing staged ABI file $abi_file"
[ -r "$profile" ] && [ -r "$key" ] || die "cannot read profile or signing key"
for value in "$release" "$arch" "$version"; do
	case "$value" in
		''|*[![:alnum:].,_+-]*) die "invalid release, architecture, or version" ;;
	esac
done

[ ! -e "$output" ] && [ ! -L "$output" ] || die "output already exists"
output_dir=$(cd "$(dirname "$output")" && pwd -P)
output=$output_dir/$(basename "$output")
work=$(mktemp -d "${output}.XXXXXXXX")
trap 'chflags -R noschg,nouchg,nosappnd,nouappnd "$work" 2>/dev/null || :
	rm -rf "$work"' EXIT
mkdir "$work/root" "$work/repo" "$work/plists"

awk '
	{ sub(/#.*/, "") }
	NF {
		for (i=1; i<=NF; i++)
			if ($i !~ /^[a-z0-9][a-z0-9_-]*$/) exit 1
		if ($1 in seen) exit 1
		for (i=2; i<=NF; i++)
			if (!($i in seen)) exit 1
		seen[$1] = 1
		print
	}
	END { if (length(seen) == 0 || length(seen) > 128) exit 1 }
' "$profile" > "$work/profile" ||
	die "invalid profile, duplicate group, or dependency out of order"

# Multiple manuals can install the same alias. Keep the install record for
# the last manual file written to that path, even if its group is unselected.
awk '
	{
		path = $1
		gsub(/\/\/+/, "/", path)
		manual = path ~ /^\.\/usr\/share\/man\// &&
		    $0 ~ /[[:blank:]]type=(file|link)([[:blank:]]|$)/
		if (NR == FNR) {
			if (manual)
				last[path] = FNR
			next
		}
		if (!manual || last[path] == FNR)
			print
	}
' "$world/METALOG" "$world/METALOG" > "$work/world.metalog"
awk -v profile="$work/profile" -v manifest="$work/world.meta" -v outdir="$work/plists" \
    -f "$scriptdir/system-plists.awk" "$work/profile" "$work/world.metalog"
if grep -Eq '^kernel([[:space:]]|$)' "$work/profile"; then
	[ "$kernel" != - ] && [ -r "$kernel/kernel.meta" ] || die "missing kernel.meta"
	awk -v profile="$work/profile" -v manifest="$work/kernel.meta" \
	    -v outdir="$work/plists" -v kernel=1 \
	    -f "$scriptdir/system-plists.awk" "$work/profile" "$kernel/kernel.meta"
fi

# Reapply metadata from the rootless stage without altering its files.
for stage in world kernel; do
	[ -f "$work/$stage.meta" ] || continue
	if [ "$stage" = world ]; then source=$world; else source=$kernel/kernel; fi
	tar -cf "$work/payload.tar" -C "$source" "@$work/$stage.meta"
	tar -xpf "$work/payload.tar" -C "$work/root"
done

# Configurations get independent baselines. Some staged defaults, such as
# /root/.profile, share an inode with an ordinary file in the base tree.
awk -F '\t' '$2 ~ /^@config / { print substr($1, 2) }' "$work"/plists/*.paths > "$work/configs"
while IFS= read -r path; do
	file=$work/root$path
	if [ "$(stat -f %l "$file")" -gt 1 ]; then
		cp -p "$file" "$work/config"
		mv -f "$work/config" "$file"
	fi
done < "$work/configs"

# A hardlink group must be contained in one bundle. The extracted snapshot
# preserves links across the selected paths, so detect an accidental split.
for paths in "$work"/plists/*.paths; do
	group=${paths##*/}
	group=${group%.paths}
	awk -F '\t' -v group="$group" -v root="$work/root" \
	    '$2 !~ /^@dir\(/ { print root substr($1, 2) "\t" group }' "$paths"
done > "$work/owners"
tab=$(printf '\t')
find -x "$work/root" -type f -links +1 -exec stat -f "%d:%i${tab}%N" {} + > "$work/links"
awk -F '\t' '
	FILENAME == ARGV[1] { owners[$1] = $2; next }
	{
		if (!($2 in owners)) exit 1
		if ($1 in group && group[$1] != owners[$2]) exit 1
		group[$1] = owners[$2]
	}
' "$work/owners" "$work/links" || die "profile splits an inode between packages"

printf 'MPORT-SYSTEM-1 %s %s\n' "$release" "$arch" > "$work/repo/catalog"
while read -r group dependencies; do
	paths=$work/plists/$group.paths
	[ -s "$paths" ] || die "package group $group has no staged assets"
	LC_ALL=C sort "$paths" | cut -f2- > "$work/plist"
	depends=
	for dep in $dependencies; do
		depends="$depends MidnightBSD-$dep:base/$dep:=$version"
	done
	name=MidnightBSD-$group
	bundle=$name-$version.mport
	ABI_FILE=$abi_file "$builder" -T system -n "$name" -v "$version" \
	    -o "$work/repo/$bundle" -s "$work/root" -p "$work/plist" \
	    -P / -O "base/$group" -t base -c "MidnightBSD $group" -D "$depends"
	digest=$(sha256 -q "$work/repo/$bundle")
	printf '%s %s\n' "$digest" "$bundle" >> "$work/repo/catalog"
done < "$work/profile"
openssl dgst -sha256 -sign "$key" -out "$work/repo/catalog.sig" "$work/repo/catalog"

# Publish a complete directory at a new path after all bundles are signed.
[ ! -e "$output" ] && [ ! -L "$output" ] || die "output already exists"
chmod 0755 "$work/repo"
mv -h "$work/repo" "$output"
