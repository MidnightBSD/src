# SPDX-License-Identifier: BSD-2-Clause
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

import target


def settings():
    return dict(user="installer_test", root="test-only-root", password="test-only-user",
                hostname="test.example", wheel=True, keymap="us", zone="UTC",
                services=["ntpd", "dumpdev"], hardening=["hide_uids", "disable_ddtrace"],
                interface="em0", wifi=False, mode4="Automatic", mode6="Automatic",
                dns="192.0.2.1 2001:db8::1", session="", packages=[], mirror="")


class ConfigTests(unittest.TestCase):
    def test_reject_unsafe_settings(self):
        for key, value in [("user", "root"), ("user", "-f"), ("user", "daemon"),
                           ("hostname", "host\nfoo"), ("zone", "../etc"),
                           ("interface", "em0;id"), ("dns", "1.1.1.1\ninvalid"),
                           ("keymap", "$(id)"), ("password", "test\nme"),
                           ("root", "a" * 129), ("services", ["unknown"]),
                           ("mirror", "-U"), ("session", "sh")]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                target.validate(dict(settings(), **{key: value}))
        with self.assertRaises(ValueError):
            target.requested(dict(settings(), packages=["-f"]))
        with self.assertRaises(RuntimeError):
            target.configure(Path("/"), settings(), Mock())

    def test_static(self):
        s = dict(settings(), mode4="Manual", address4="192.0.2.7/24", router4="192.0.2.1",
                 mode6="Manual", address6="2001:db8::7/64", router6="2001:db8::1")
        rc, dns, wpa = target.network(s)
        self.assertIn('ifconfig_em0="inet 192.0.2.7/24"', rc)
        self.assertIn('ipv6_defaultrouter="2001:db8::1"', rc)
        self.assertEqual(dns, ["192.0.2.1", "2001:db8::1"])
        self.assertFalse(wpa)
        with self.assertRaises(ValueError):
            target.network(dict(s, router6="::1%$(id)"))

    @patch("target.subprocess.run")
    def test_configuration(self, run):
        s = dict(settings(), interface="iwm0", wifi=True, ssid='My "Wi-Fi"',
                 wifi_password="example-only", local_rtc=True)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for directory in ("etc", "boot", "var/db", "usr/share/zoneinfo"):
                (root / directory).mkdir(parents=True)
            (root / "usr/share/zoneinfo/UTC").write_bytes(b"zone")
            (root / "etc/fstab").touch()
            (root / "etc/rc.conf").write_text('zfs_enable="YES"\n')
            retry = Mock(return_value=True)
            with patch.object(target, "packages", side_effect=[RuntimeError("offline"), None]) as install:
                target.configure(root, s, Mock(), retry)
            retry.assert_called_once_with("offline")
            self.assertEqual(install.call_count, 2)
            self.assertTrue((root / "etc/wall_cmos_clock").exists())
            rc = (root / "etc/rc.conf").read_text()
            for line in ['zfs_enable="YES"', 'ifconfig_wlan0="WPA DHCP"',
                         'wlans_iwm0="wlan0"', 'ntpd_enable="YES"',
                         'sshd_enable="NO"', 'dumpdev="AUTO"']:
                self.assertIn(line, rc)
            self.assertIn("see_other_uids=0", (root / "etc/sysctl.conf").read_text())
            self.assertIn("allow_destructive_dtrace=0", (root / "boot/loader.conf").read_text())
            wpa = root / "etc/wpa_supplicant.conf"
            self.assertEqual(wpa.stat().st_mode & 0o777, 0o600)
            self.assertNotIn(s["wifi_password"], wpa.read_text())
            self.assertIn(s["ssid"].encode().hex(), wpa.read_text())
            self.assertEqual(run.call_count, 2)
            for call, secret in zip(run.call_args_list, (s["root"], s["password"])):
                self.assertNotIn(secret, str(call.args))
                self.assertEqual(call.kwargs["input"], secret.encode())
                self.assertEqual(call.args[0][-2:], ["-h", "0"])

    @patch("target.subprocess.run")
    def test_desktop_receipt(self, run):
        s = dict(settings(), session="Midnight Workspace", login=True, mirror="uk")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "etc").mkdir()
            (root / "index.db").touch()
            (root / "catalog.tsv").write_text("vim\t1\tEditor\tvim.mport\n-f\t2\tBad\tbad.mport\n"
                                              "bad\t1\tBad\t../bad.mport\n")
            self.assertEqual(list(target.catalog(root)), ["vim"])
            run.return_value.returncode = 0
            with patch.object(target, "MEDIA", root):
                with self.assertRaisesRegex(RuntimeError, "Missing desktop"):
                    target.packages(root, s, Mock())
                self.assertFalse((root / "etc/bsdinstall-desktop").exists())
                for item in ("bin/midnight-wm", "etc/rc.d/mlogind", "etc/rc.d/dbus"):
                    path = root / "usr/local" / item
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.touch(mode=0o755)
                target.packages(root, s, Mock())
            self.assertEqual((root / "etc/bsdinstall-desktop").stat().st_size, 0)
            self.assertIn('mlogind_enable="YES"', (root / "etc/rc.conf").read_text())
            self.assertTrue(os.access(root / "usr/local/etc/X11/xinit/xinitrc.d/default-session.sh", os.X_OK))
