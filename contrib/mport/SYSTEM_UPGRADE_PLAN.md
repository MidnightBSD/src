# mport system upgrade implementation plan

`mport system-upgrade` will install a coordinated MidnightBSD base and kernel update while preserving administrator configuration and providing a bootable rollback. The first milestone is a same-release patch update on an already registered ZFS VM. Use it to prove the complete update and rollback before supporting existing distribution-set installs, cross-release upgrades, and UFS.

The package registry and bundles already distinguish `app` and `system`, and bulk `mport upgrade` filters out installed system packages. The static rescue targets already include `mport`, `mport.create`, `mport.install`, and `mport.delete`. The remaining work covers configuration assets, release packaging and registration, update planning, and safe application and activation. [Application upgrade filter](libmport/upgrade.c) · [Rescue build targets](rescue/Makefile)

## First milestone implementation

The first implementation uses an offline, signed catalog and prebuilt `.mport` bundles. `system-upgrade` runs inside a jail or with `-c` against a prepared target. MidnightBSD `src` includes a `stage-packages` target and imports the updater in mport 2.8.9. [Command reference](mport/mport.1) · [Signed update regression test](tests/mport_system_upgrade_test) · [Release build integration](https://github.com/MidnightBSD/src/pull/724) · [mport vendor import](https://github.com/MidnightBSD/src/pull/725)

## FreeBSD pkgbase reference

The FreeBSD base build tags configuration files in its staged install metadata. The plist generator translates the tags into `@config` entries. In pkg 2.9.4, the manifest records the managed paths and the installed package database retains the pristine contents shipped for each path. [FreeBSD plist generator](https://github.com/freebsd/freebsd-src/blob/main/release/scripts/mtree-to-plist.awk) · [pkg 2.9.4 manifest writer](https://github.com/freebsd/pkg/blob/2.9.4/libpkg/pkg_manifest.c#L1214) · [pkg 2.9.4 database schema](https://github.com/freebsd/pkg/blob/2.9.4/libpkg/pkgdb.c#L558)

At upgrade time, pkg compares the live file with the previous shipped default. If they match, pkg installs the new default. If the live file has edits, pkg attempts a three-way merge with the previous default as the common ancestor. On conflict it leaves the live file in place and publishes the new default as `.pkgnew`. For first-time adoption, pkg can save a pre-existing unmanaged file as `.pkgsave` and install its default. pkg records the new pristine contents for future upgrades even when the installed file contains a merge. [Merge and conflict handling](https://github.com/freebsd/pkg/blob/2.9.4/libpkg/pkg_add.c#L200) · [File publication](https://github.com/freebsd/pkg/blob/2.9.4/libpkg/pkg_add.c#L1226) · [Configuration regression tests](https://github.com/freebsd/pkg/blob/2.9.4/tests/frontend/configmerge.sh)

## 1. Add managed configuration assets

- Add `@config` and its owner, group, and mode form to the plist and bundle formats. Append any new persisted asset values so existing numeric values remain stable. Version or otherwise gate the format so older clients reject bundles containing the new asset before extraction. Retain the existing `@sample` behavior for ports.
- Add a registry migration for canonical target paths, owning package, pristine contents and digest, and pending conflict state. Store exact bytes, including empty files and files without a final newline. A merged live file and a backup made from the live system are both unsuitable as future merge ancestors. Advance the recorded default with the package registration and retain the previous ancestor for unresolved paths.
- Update create, archive merge, fake checking, installation, deletion, ownership queries, and verification to recognize the asset. Have `verify` distinguish locally edited managed files and pending conflicts from missing files and damaged immutable payloads. Keep existing installations and older readable bundles working through the registry migration.
- Use a built-in, bounded text merge that can run inside static `/rescue/mport`. Evaluate pkg's merge implementation and dependencies against the cases below before selecting it. Keep merge decisions independent of filesystem writes so they can be reused by the dry run and tested directly.

The existing `@sample` handler creates a destination when it is absent. It has no stored ancestor for the destination. The existing updater makes a backup bundle, deletes the old package, and installs the new bundle. That path can remove files or ownership records needed by the merge. [Sample handler](libmport/bundle_read_install_pkg.c) · [Current package replacement](libmport/bundle_read_update_pkg.c)

### Configuration decisions

Apply the first matching rule for each path.

| Condition | Action |
| --- | --- |
| A package drops a managed path | Remove it only if the live file still matches the previously shipped default. Otherwise preserve it and report that package ownership ended. |
| Destination is missing | Install the new default. This also restores a deliberately deleted managed file in the first implementation. |
| Live bytes already match the new default, or the old and new defaults match | Keep the live file as-is. |
| Live bytes match the old default | Install the new default. |
| Both sides changed and the merge is clean | Install the merged bytes, then record the new pristine default. |
| Merge conflicts, the contents fall outside the text merge limits, or an existing destination has no verified ancestor | Preserve the live path and save a protected, uniquely named `.mportnew` candidate for review. |

Read the old baseline and live file before cleanup. Verify incoming content in staging. Resolve paths relative to the target root and validate path components, file types, and ownership. Open and inspect files without following unexpected links, and detect changes between inspection and publication. Publish complete files by same-directory rename with the intended metadata. Protect candidates at least as strictly as the destination and keep configuration contents out of logs. Treat unsafe path resolution and I/O errors as apply failures. Use the repository's Splint annotation conventions for configuration paths, bundle input, and database I/O. [Repository C guidelines](AGENTS.md)

For a conflict, persist the path, package versions, ancestor, and candidate location. Require explicit resolution before another update can advance that path. Keep the staged root available for administrator changes, then validate the resolved live file and rerun applicable finalization before activation. Treat ownership transfers and file-type changes as explicit release operations. Reject unplanned transitions before applying the update.

## 2. Build and register system packages

- Reuse the MidnightBSD world and kernel staging targets and their `METALOG` package and config tags. Generate mport plists and build namespaced bundles with `mport.create -T system` and prefix `/`. Preserve the release manifest's modes, ownership, flags, links, and kernel build identity. Start with the required runtime and kernel set, then add optional components with explicit dependencies and replacement rules. [World and kernel staging](https://github.com/MidnightBSD/src/blob/658e0c7ad442f71fe7c9e4ccf7c8d626498e67c8/Makefile.inc1#L2033) · [MidnightBSD plist generator](https://github.com/MidnightBSD/src/blob/658e0c7ad442f71fe7c9e4ccf7c8d626498e67c8/release/scripts/mtree-to-plist.awk) · [Package creation options](libexec/mport.create/mport.create.1)
- Establish an explicit policy for configuration and generated state. Package shipped defaults that administrators can edit. Keep host keys and similar machine-generated state outside bundle payloads. Validate account and group updates, and regenerate derived files from the finalized target configuration. [Existing runtime hook](https://github.com/MidnightBSD/src/blob/658e0c7ad442f71fe7c9e4ccf7c8d626498e67c8/release/packages/runtime.ucl#L18) · [Existing kernel hook](https://github.com/MidnightBSD/src/blob/658e0c7ad442f71fe7c9e4ccf7c8d626498e67c8/release/packages/kernel.ucl#L17)
- Install the initial registered system into the test image from verified packages so that its baseline is known. Add distribution-set adoption in a later phase. Seed ownership and pristine configuration from verified artifacts for the **installed** release while preserving live files. Report paths whose ancestor cannot be established. [Current MidnightBSD installation media scope](https://github.com/MidnightBSD/src/blob/658e0c7ad442f71fe7c9e4ccf7c8d626498e67c8/release/packages.md#L80)

### Stage-backed producer prototype

`release/create-system-repo.sh` accepts a world stage, a kernel stage or `-` for a world-only catalog, a profile file, a target release and architecture, a package version, a signing key, and a new output directory. The world stage supplies `METALOG` and the target ABI file at `usr/bin/uname`. The kernel stage supplies `kernel.meta` and the `kernel/` payload tree. `MPORT_CREATE` selects the package builder and `ABI_FILE` can identify a staged binary elsewhere.

Each profile line names a package group followed by its required groups. List dependencies before their consumers. For example, the following profile selects the core libraries, runtime, and one staged kernel.

```text
clibs
runtime clibs
kernel clibs runtime
```

The prototype restores staged file attributes from the selected metadata in a temporary tree and publishes the bundles with their signed catalog. It selects non-debug groups and leaves generated account databases, host keys, and update state to the target. It gives each managed configuration its own inode in the package so that updating a default such as `/root/.profile` leaves its staged hardlink alias independent. The profile must describe the release's dependency closure.

Regular payloads carry file flags and preserve hardlink groups within a bundle. Directory entries carry ownership and mode through `@dir`. System finalization validates `/var/empty` when it is in the signed package set and applies `schg` while preserving its other flags. General directory flag metadata remains future work.

## 3. Plan the complete system update

- Add a system catalog with a dedicated trust configuration. Sign the release identity, architecture, package set, and bundle hashes. Verify the catalog and fetch the complete update before applying. Match each bundle's verified identity and contents to the plan, including local media installs. Use an explicit target release for compatibility checks. The current application index fetch verifies a checksum obtained alongside the index. [Current index fetch](libmport/fetch.c)
- Start from the installed system set and compute the required dependency closure, replacement order, and approved removals. Check kernel and module compatibility, required providers, package locks, available space, and ownership collisions with both system and application packages. Abort before application if any required component cannot move to the target release. Keep automatic removal of essential packages outside application operations.
- Add `mport system-upgrade` and a dry-run mode that shows the release, package actions, and configuration outcomes with no changes to installed files or package registration. Revalidate the plan against the target registry and filesystem before applying. Enforce the system package policy at library mutation entry points used by `add`, `install`, `update`, recursive dependencies, and removal commands. Use an explicit authorization context for the installer, updater, and rescue workflows. [Existing CLI dispatch](mport/mport.c) · [Direct update primitive](libmport/update_primative.c) · [Automatic removal](libmport/autoremove.c)

## 4. Apply and activate the update

1. Serialize writes to the target and create an inactive ZFS boot environment. Keep the package registry, system files, and generated state in the same rollback scope. Check separately mounted or shared paths before applying. Detect changes to the source registry made after cloning, including application installs, and require a fresh candidate if it diverges.
2. Apply the verified plan in the inactive root using the static updater. Stage new files and preserve live configuration before replacing anything. Keep the operation state recoverable across interruption. Package metadata, configuration baselines, and filesystem changes must describe the same completed update before the candidate can be activated.
3. Run finalization inside the target root with no service restarts on the running system. Rebuild password and services databases and kernel module hints as needed. Validate the resulting files, required account and group entries, kernel and modules, and boot prerequisites. Block activation on validation failures or unresolved boot- or login-critical configuration conflicts.
4. Make the candidate available for a trial boot after successful validation. Retain the previous boot environment for rollback and verify that the registry and files revert together. Exercise recovery with the actual `/rescue/mport` shipped on the test image. [FreeBSD boot environment workflow](https://docs.freebsd.org/en/books/handbook/cutting-edge/#major-upgrade-with-zfs)

### Automated ZFS trial boot

Run `/rescue/mport system-upgrade --boot-environment NAME catalog signature public-key` on a same-release ZFS host whose operating system is already registered in mport. The updater requires a single root filesystem with no additional live mounts except `/dev`. Keep package and configuration changes paused until accepting or discarding the trial. The updater checks the source registry and its journals for changes during cloning and application.

The command stages the verified bundles, creates a new clone of the current default boot environment, and applies and finalizes the update inside the clone. After unmounting the validated candidate it schedules a one-time boot. Reboot to test it, then use `bectl activate NAME` to keep the candidate or reboot again to return to the original default. Use `bectl activate -T` to cancel a scheduled trial before reboot. If the apply fails or is interrupted, use `bectl list` to find the retained candidate. Mount it for review, or unmount it and retry with a fresh name.

### Kernel-first UFS2 update

Start with a registered same-release system on a single UFS2 root filesystem with no additional mounts except `/dev`. `/rescue/mport system-upgrade --ufs-kernel catalog signature public-key` verifies and saves the complete update and checks the installed package set. It extracts the new kernel package into a private root, generates module hints, saves the old kernel and modules in `/boot/kernel.old`, and schedules the staged kernel for one boot with `nextboot`. The original default kernel, world, and package registrations stay in use until the second phase. The signed catalog, bundles, and trial token are saved in `/var/db/mport/system-ufs` so the update can finish without the source repository.

Reboot into the staged kernel and use `/rescue/mport system-upgrade --ufs-world` in single-user mode with the root mounted read-write. The command verifies the kernel path, trial token, and signed kernel digest, then revalidates the saved catalog before applying it. Resolve configuration conflicts during the trial boot with `--ufs-resolve`, then repeat `--ufs-world` to complete finalization. A failed kernel trial can return to the original kernel and world on the next reboot. Recovery after interruption during world installation requires restoring the root and package registry from a verified backup on separate storage. [Command reference](mport/mport.1)

The amd64 BIOS/GPT QEMU pilot used one UFS2 root partition. It verified the preserved kernel and modules in `kernel.old`, refusal to apply userland before the trial, and fallback on the next reboot when userland installation was skipped. It also verified module loading during the trial, rejection of a modified saved catalog, offline userland installation, configuration merge and conflict resolution, and reboot into the new default kernel. UEFI validation remains open.

## First milestone acceptance checks

- Exercise fresh configuration installation, unchanged defaults, nonoverlapping and overlapping edits, an empty default, a missing ancestor, obsolete configs, and repeated upgrades after a conflict. Verify that pre-existing candidates, file permissions, and local edits survive retries. Cover symlink and hardlink handling in an isolated target root.
- Prove that app commands cannot mutate system packages through normal or dependency paths. Confirm that a dry run leaves installed files and registry unchanged and that a bad signature, missing bundle, locked required package, or wrong release blocks application.
- On a ZFS VM, install two revisions of a small base and kernel set. Interrupt the update during staging and application, then recover or discard the candidate and boot the previous environment. Complete the upgrade, boot the new environment, verify live config and generated databases, then roll back and verify package registrations, kernel and module versions, and configuration together.
