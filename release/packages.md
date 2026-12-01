# Packages on MidnightBSD installation media

MidnightBSD DVD images can carry a selected subset of a normal, blessed mport
repository.  The DVD contains the complete repository index but only the
package bundles needed for the installer choices and their runtime dependency
closure.  This keeps the image bounded while leaving the installed system with
a complete package catalog for later network use.

## Repository input

Build and bless the packages with Magus before building the release.  The
directory passed as `MPORT_REPOSITORY` must contain the uncompressed
`index.db` produced by `magus-bless` and every `.mport` bundle referenced by
that index.  The index and bundles must all come from the same Magus run and
match the release architecture and OS version.

The default repository location is:

```text
/usr/mports/Packages/${TARGET_ARCH}/All
```

`/usr/mports` is the canonical MidnightBSD mports path.  A release
configuration can override the repository and top-level choices:

```sh
MPORT_REPOSITORY="/path/to/blessed/repository"
DVD_PACKAGE_ROOTS="midnightbsd-desktop bash zsh sudo screen tmux nano vim rsync git"
```

`NOPKG` continues to disable third-party package staging.  Package payloads
are currently added only to `dvd1.iso`.

## Staging

`release/scripts/pkg-stage.sh` validates every configured root against the
blessed index, follows the `depends` table recursively, and copies the exact
bundle selected by each package name and version.  It rejects ambiguous or
missing index entries, missing bundles, unsafe filenames, and SHA-256
mismatches.  A staging failure stops the DVD build rather than producing
incomplete offline media.

The resulting `/packages` directory contains:

- `index.db`: the complete blessed repository index, including remote entries
  and mirrors.
- `installer.tsv`: curated application roots and their default checklist
  state.  `midnightbsd-desktop` is selected by default.
- `catalog.tsv`: a sanitized, searchable catalog of application packages.
- `.mport` files: only the configured roots and their recursive dependencies.

Only application roots (`packages.type = 0`) are offered.  The type stored in
the full index is not changed.

## Installer behavior

bsdinstall mounts the DVD package directory read-only at `/packages` inside
the target system.  Its package screen provides a curated checklist plus a
name-and-description search of the full catalog.  Search results are marked
as either present on the DVD or requiring the network.

The complete index is copied to `/var/db/mport/index.db` if the target does not
already have one.  Selected packages are installed with:

```sh
mport -U -c "$BSDINSTALL_CHROOT" install -y package-name
```

`mport install` is preferable to `mport add` here.  It uses the blessed index,
checks package hashes, resolves exact dependency versions, marks dependencies
automatic, uses `/packages` before attempting a download, and supports the
advanced network search.  `-U` prevents an index refresh during installation
without disabling downloads for bundles absent from the DVD.

Local curated packages must have their complete dependency closure on the
DVD.  Network-only installation failures are reported and return the user to
the package menu; they do not invalidate an otherwise completed base-system
installation.

## Test catalogs for system packages

This target requires a vendored mport release that includes the system catalog
producer. Once that release is imported, build and stage its tools with world.

After building world and the primary kernel from the same source tree and
object directory, run the rootless staging targets with fresh staging paths.
Use the same `TARGET` and `TARGET_ARCH` as the builds. Then create the signed
mport catalog with an explicit package revision and signing key.

```sh
make stage-packages WSTAGEDIR=/build/worldstage KSTAGEDIR=/build/kernelstage
make create-system-packages \
    WSTAGEDIR=/build/worldstage KSTAGEDIR=/build/kernelstage \
    MPORT_SYSTEM_VERSION=4.2.1 \
    MPORT_SYSTEM_SIGNING_KEY=/secure/mport-system-signing.pem \
    MPORT_SYSTEM_REPO=/build/mport-system-repo/4.2.1
```

`create-system-packages` reads `METALOG` from the world stage and `kernel.meta`
from the kernel stage. The signed catalog release comes from `newvers.sh` and
the machine is `TARGET`, matching `uname -m` on the target. The package
revision is independent of the catalog release. Keep the private key on the
build host and distribute its public key through a trusted channel.

The default profile, `release/packages/mport-base.profile`, contains core
libraries, runtime, rc, rescue, and the primary kernel. It is intended for
jail and pre-boot validation. A profile override can be supplied with
`MPORT_SYSTEM_PROFILE`. Each line names one group followed by its required
groups, which must be listed earlier in the file. The default builder is the
static `mport.create` from the world build. Use `MPORT_SYSTEM_CREATE` to select
a compatible host-native builder when cross-building.

The catalog and bundles are written together to a new repository directory.
Copy that directory and the public key into a prepared target root. For an
initial registration in an empty target, run the static updater from the
build host as shown below.

```sh
/rescue/mport -c /path/to/target system-upgrade --bootstrap \
    /repo/catalog /repo/catalog.sig /public.pem
```

For an amd64 UFS multi-user smoke test, use
`MPORT_SYSTEM_PROFILE=release/packages/mport-vm.profile` with a kernel stage
that includes `ipfw.ko`. Supply the VM's partition layout, `fstab`, and loader
settings. The test profile includes the startup tools, `/usr/sbin/mport` and
its shared libraries, and the static tools in `/rescue`.
System finalization verifies the packaged `/var/empty` and sets `schg`.

This target is invoked explicitly. Release media still start from distribution
sets and the DVD application repository follows the workflow above. Production
release images and base installer support are follow-up work.

## Validation checklist

- Exercise dependency cycles, shared dependencies, missing bundles, duplicate
  roots, invalid types, and incorrect hashes with a synthetic index.
- Confirm that a disconnected installation of `midnightbsd-desktop` uses only
  DVD bundles and records its dependencies as automatic.
- Confirm that remote search results install when networking and DNS are
  configured and fail cleanly otherwise.
- Boot-test `dvd1.iso`, revisit Packages from Final Configuration, and verify
  package-media unmounting.
- Verify that disc1, bootonly, and memory-stick images do not gain the DVD
  package payload.
