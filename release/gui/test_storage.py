# SPDX-License-Identifier: BSD-2-Clause
"""Exercise installation boundaries without invoking disk management tools."""

import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import storage

ARCHIVES = ("base.txz", "kernel.txz")
PROVIDER = """<mesh><class><name>DISK</name><geom>
<provider id="example"><name>ada0</name><mode>r0w0e0</mode>
<mediasize>34359738368</mediasize><config><descr>Test</descr>
<ident>serial</ident></config></provider></geom></class></mesh>"""
ZFSBOOT = Path(__file__).resolve().parents[2] / "usr.sbin/bsdinstall/scripts/zfsboot"


class StorageTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.run = Mock(return_value=PROVIDER)
        for change in (patch.multiple(storage, _run=self.run, RUN=self.root,
                                      LIVE=self.root / "live", DIST=self.root,
                                      ZFSBOOT=ZFSBOOT, PACKAGES=self.root / "packages"),
                       patch.object(storage.os, "geteuid", return_value=0)):
            change.start()
            self.addCleanup(change.stop)
        storage.LIVE.touch()
        self.disk, = storage.disks()
        lines = []
        for name in ARCHIVES:
            data = name.encode()
            (self.root / name).write_bytes(data)
            lines.append(f"{name}\t{hashlib.sha256(data).hexdigest()}\t1")
        (self.root / "MANIFEST").write_text("\n".join(lines))

    def test_selection(self):
        for value in ("cd0", "md0", "da0p1", "ada0 da1", "../ada0"):
            self.run.return_value = PROVIDER.replace("ada0", value)
            self.assertFalse(storage.disks())
        for value in ("r1w0e0", "r1w1e1", ""):
            self.run.return_value = PROVIDER.replace("r0w0e0", value)
            self.assertFalse(storage.disks())
        self.run.return_value = PROVIDER.replace("serial", "other")
        self.assertNotEqual(storage.disks()[0]["ident"], self.disk["ident"])

    def test_preflight(self):
        for bad in (("base.txz",), ARCHIVES * 2, ARCHIVES + ("../other.txz",)):
            with self.assertRaises(ValueError):
                storage.install(self.disk, 0, bad, Mock(), Mock())
        with self.assertRaises(ValueError):
            storage.install(self.disk, 30, ARCHIVES, Mock(), Mock())
        (self.root / "kernel.txz").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "Checksum"):
            storage.install(self.disk, 0, ARCHIVES, Mock(), Mock())
        storage.LIVE.unlink()
        with self.assertRaises(PermissionError):
            storage.install(self.disk, 0, ARCHIVES, Mock(), Mock())
        self.assertTrue(all(c.args[0] == "/sbin/sysctl" for c in self.run.call_args_list))

    def test_hotplug(self):
        self.run.side_effect = [PROVIDER, "", PROVIDER.replace("serial", "other"), "", ""]
        with self.assertRaisesRegex(RuntimeError, "changed"):
            storage.install(self.disk, 0, ARCHIVES, Mock(), Mock())
        self.assertNotIn("/usr/sbin/bsdinstall", [c.args[0] for c in self.run.call_args_list])

    def test_install(self):
        # Simulate a second pool being used by a rescue session throughout.
        storage.PACKAGES.mkdir()
        calls = []
        mounts = []
        pool = "zroot_123456789"
        root = None

        def run(cmd, *args, env=None):
            nonlocal root
            if cmd == "/sbin/sysctl":
                return PROVIDER
            if cmd == "/sbin/mount":
                return "\n".join(mounts)
            if cmd == "/sbin/zpool" and args[0] == "list":
                return f"rescue\t/other\n{pool}\t{root}" if root else "rescue"
            if cmd == "/usr/sbin/bsdinstall":
                calls.append(args[0])
                root = Path(env["BSDINSTALL_CHROOT"])
                self.assertEqual(env["ZFSBOOT_DISKS"], "ada0")
                self.assertEqual(env["ZFSBOOT_SWAP_SIZE"], "2g")
                self.assertEqual(env["nonInteractive"], "YES")
                if args[0] == "zfsboot":
                    mounts.append(f"{pool}/ROOT/default {root} zfs")
                if args[0] == "mount":
                    mounts.extend([f"devfs {root}/dev devfs", f"/packages {root}/packages nullfs",
                                   f"/dev/gpt/efiboot123456789 {root}/boot/efi msdosfs"])
                if args[0] == "bootconfig":
                    (root / "boot/efi/efi/boot").mkdir(parents=True)
                    (root / "boot/loader.efi").write_bytes(b"loader")
                    (root / "boot/efi/efi/boot/bootx64.efi").write_bytes(b"loader")
                if args[0] == "config":
                    (root / "boot/loader.conf").write_text('zfs_load="YES"')
            elif cmd == "/usr/bin/tar":
                calls.append(args[1].name)
            elif cmd == "/sbin/umount":
                calls.append(args[0].name)
            elif cmd == "/sbin/zpool" and args == ("export", pool):
                calls.append("export")
                root.rename(self.root / "exported")
                root.mkdir()
            else:
                self.fail((cmd, args))

        self.run.side_effect = run
        with patch.object(storage.secrets, "randbelow", return_value=23456789):
            storage.install(self.disk, 2, ARCHIVES, lambda path: calls.append("settings"), Mock())
        self.assertEqual(calls, ["zfsboot", "mount", *ARCHIVES, "bootconfig", "config",
                                 "settings", "entropy", "packages", "dev", "efi", "export"])

    def test_unmount_failure_preserves_files(self):
        target = self.root / "mounted"
        target.mkdir()
        data = target / "file"
        data.touch()
        self.run.side_effect = [f"devfs {target}/dev devfs", RuntimeError("busy"), ""]
        with self.assertRaisesRegex(RuntimeError, "busy"):
            storage._cleanup(target, "zroot_123456789")
        self.assertTrue(data.exists())


class LiveLayoutTest(unittest.TestCase):
    def test_zfsboot(self):
        # Replace execution with a recorder and hide all external tools.
        # Use the installed bsdconfig helpers for the shell's size parsing.
        script = ZFSBOOT.read_text().replace("/etc/midnightbsd-live", "/dev/null")
        script = script.replace("[ -f /dev/null ]", "[ -c /dev/null ]")
        start = script.index('if [ -n "$ZFSBOOT_LIVE_ID" ]; then', script.index("f_dialog_title \"$msg_zfs_configuration\""))
        script = script[:start] + """
PATH=/nonexistent
geom() { echo "Mode: r0w0e0"; }
awk() { /usr/bin/awk "$@"; }
f_eval_catch() {
    case "$1" in -d) shift ;; -k) shift 2 ;; esac
    shift 2
    printf -- "$@"
    echo
}
""" + script[start:]
        with tempfile.TemporaryDirectory() as tmp:
            env = dict(storage.ENV, nonInteractive="YES", ZFSBOOT_LIVE_ID="123456789",
                       ZFSBOOT_DISKS="ada0", BSDINSTALL_TMPBOOT=tmp, BSDINSTALL_TMPETC=tmp,
                       BSDINSTALL_CHROOT=tmp, TMPDIR=tmp)
            result = subprocess.run(["/bin/sh"], env=env, input=script,
                                    capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        commands = result.stdout
        self.assertIn('gpart create -s gpt "ada0"', commands)
        self.assertIn('newfs_msdos "/dev/ada0p1"', commands)
        self.assertIn('"/dev/gpt/swap123456789"', commands)
        self.assertIn('"/dev/gpt/efiboot123456789"', commands)
        self.assertIn('zpool create', commands)
        self.assertIn('ada0p4', commands)
        for forbidden in ("geli detach", "zpool export", "zpool destroy", "graid delete"):
            self.assertNotIn(forbidden, commands)


if __name__ == "__main__":
    unittest.main()
