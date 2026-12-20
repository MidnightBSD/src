# SPDX-License-Identifier: BSD-2-Clause
"""Whole-disk GPT/ZFS installation from a MidnightBSD live image."""

import fcntl
import hashlib
import os
from pathlib import Path
import re
import secrets
import subprocess
import tempfile
import xml.etree.ElementTree as ET

DIST = Path("/usr/midnightbsd-dist")
LIVE = Path("/etc/midnightbsd-live")
PACKAGES = Path("/packages")
RUN = Path("/var/run")
ZFSBOOT = Path("/usr/libexec/bsdinstall/zfsboot")
ENV = {"PATH": "/sbin:/bin:/usr/sbin:/usr/bin", "LC_ALL": "C", "TERM": "dumb"}


def _run(*args, env=ENV):
    result = subprocess.run(args, env=env, stdin=subprocess.DEVNULL,
                            capture_output=True, text=True, errors="replace")
    if result.returncode:
        detail = (result.stderr or result.stdout).strip()[-500:]
        raise RuntimeError(f"{' '.join(map(str, args))} failed. {detail}")
    return result.stdout


def disks():
    """GEOM propagates opens on partitions, labels, swap and pools to DISK."""
    mesh = ET.fromstring(_run("/sbin/sysctl", "-n", "kern.geom.confxml"))
    candidates = []
    for provider in mesh.findall("./class[name='DISK']/geom/provider"):
        name = provider.findtext("name", "")
        if not re.fullmatch(r"(?:ada|da|nda|nvd|vtbd)[0-9]+", name):
            continue
        if provider.findtext("mode") != "r0w0e0":
            continue
        size = int(provider.findtext("mediasize", "0"))
        if size < 8 * 2**30 or not provider.get("id"):
            continue
        # Include the GEOM instance even for virtual disks with no serial.
        ident = hashlib.sha256(ET.tostring(provider)).hexdigest()
        candidates.append(dict(name=name, size=size, ident=ident,
                               description=provider.findtext("config/descr") or name))
    return candidates


def _verify(distributions):
    if (not {"base.txz", "kernel.txz"}.issubset(distributions)
            or len(set(distributions)) != len(distributions)):
        raise ValueError("Select base and kernel exactly once.")
    sums = {}
    for line in (DIST / "MANIFEST").read_text().splitlines():
        name, checksum, *_ = line.split("\t")
        if name in sums:
            raise ValueError(f"Duplicate manifest entry for {name}.")
        sums[name] = checksum
    for name in distributions:
        if not re.fullmatch(r"[a-z0-9][a-zA-Z0-9_.-]*\.txz", name) or name not in sums:
            raise ValueError("Unknown distribution selected.")
        archive = DIST / name
        if archive.is_symlink() or not archive.is_file():
            raise ValueError(f"Missing distribution {name}.")
        digest = hashlib.sha256()
        with archive.open("rb") as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(chunk)
        if digest.hexdigest() != sums[name]:
            raise ValueError(f"Checksum verification failed for {name}.")


def _mounts():
    return {parts[1]: (parts[0], parts[2])
            for parts in map(str.split, _run("/sbin/mount", "-p").splitlines())}


def _cleanup(target, pool):
    # Only touch mounts in our private altroot and our own newly created pool.
    # Do not use umount -a or force-export a pool on a rescue desktop.
    mounts = _mounts()
    errors = []
    for path in ("packages", "dev", "boot/efi"):
        if str(target / path) in mounts:
            try:
                _run("/sbin/umount", target / path)
            except RuntimeError as error:
                errors.append(str(error))
    for row in _run("/sbin/zpool", "list", "-Ho", "name,altroot").splitlines():
        if row.split("\t") == [pool, str(target)]:
            try:
                _run("/sbin/zpool", "export", pool)
            except RuntimeError as error:
                errors.append(str(error))
    if errors:
        raise RuntimeError("\n".join(errors))
    target.rmdir()


def install(disk, swap_gib, distributions, configure, progress):
    """Run after confirmation. Call configure(Path) while the target is mounted."""
    if os.geteuid() or not LIVE.is_file() or LIVE.is_symlink():
        raise PermissionError("Installation requires the MidnightBSD live image.")
    if "ZFSBOOT_LIVE_ID" not in ZFSBOOT.read_text():
        raise RuntimeError("This image lacks live installation support.")
    if type(swap_gib) is not int or swap_gib < 0:
        raise ValueError("Swap must be a nonnegative number of GiB.")
    disk = dict(disk)
    distributions = tuple(distributions)
    with (RUN / "midnightbsd-install.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise RuntimeError("Another installation is in progress.") from error
        progress("Verifying installation media")
        _verify(distributions)
        if disk not in disks() or disk["size"] < (swap_gib + 8) * 2**30:
            raise ValueError("Disk changed, is busy or has insufficient space.")
        # Unique GPT labels keep fstab stable when the live USB is removed.
        suffix = str(100000000 + secrets.randbelow(900000000))
        pool = "zroot_" + suffix
        if pool in _run("/sbin/zpool", "list", "-Ho", "name").splitlines():
            raise RuntimeError("Installation pool name already in use.")
        if any(Path("/dev/gpt", label + suffix).exists()
               for label in ("efiboot", "gptboot", "swap", "zfs")):
            raise RuntimeError("Installation partition labels already in use.")
        with tempfile.TemporaryDirectory(dir=RUN) as work:
            # Keep the target outside TemporaryDirectory. Recursive cleanup
            # after a failed unmount must never descend into the installation.
            target = Path(tempfile.mkdtemp(dir=RUN, prefix="install-"))
            try:
                _install(disk, swap_gib, distributions, configure, progress,
                         Path(work), target, suffix, pool)
            finally:
                _cleanup(target, pool)


def _install(disk, swap, distributions, configure, progress, work, target, suffix, pool):
    log = work / "install.log"
    env = dict(ENV, TMPDIR=str(work), BSDINSTALL_CHROOT=str(target),
               BSDINSTALL_LOG=str(log), nonInteractive="YES",
               ZFSBOOT_LIVE_ID=suffix, ZFSBOOT_DISKS=disk["name"],
               ZFSBOOT_SWAP_SIZE=f"{swap}g")

    def step(name):
        try:
            _run("/usr/sbin/bsdinstall", name, env=env)
        except RuntimeError as error:
            detail = log.read_text(errors="replace")[-600:] if log.exists() else ""
            raise RuntimeError(f"{error}\n{detail}") from error

    progress("Creating GPT partitions and the ZFS boot environment")
    if disk not in disks():
        raise RuntimeError("The selected disk changed or is now in use.")
    step("zfsboot")
    if _mounts().get(str(target)) != (pool + "/ROOT/default", "zfs"):
        raise RuntimeError("The new ZFS boot environment was not mounted.")
    step("mount")
    mounts = _mounts()
    if (mounts.get(str(target / "dev")) != ("devfs", "devfs")
            or mounts.get(str(target / "boot/efi")) != ("/dev/gpt/efiboot" + suffix, "msdosfs")
            or (PACKAGES.is_dir() and
                mounts.get(str(target / "packages")) != ("/packages", "nullfs"))):
        raise RuntimeError("Missing target device, EFI or package filesystem.")
    for name in distributions:
        progress(f"Extracting {name}")
        _run("/usr/bin/tar", "-xf", DIST / name, "-C", target, "--exclude", "boot/efi")
    progress("Installing BIOS and UEFI boot files")
    step("bootconfig")
    step("config")
    loader = (target / "boot/loader.efi").read_bytes()
    if not loader or (target / "boot/efi/efi/boot/bootx64.efi").read_bytes() != loader:
        raise RuntimeError("UEFI loader installation failed.")
    if 'zfs_load="YES"' not in (target / "boot/loader.conf").read_text():
        raise RuntimeError("ZFS boot configuration failed.")
    progress("Configuring the installed system")
    configure(target)
    step("entropy")
    progress("Unmounting the installed system")
