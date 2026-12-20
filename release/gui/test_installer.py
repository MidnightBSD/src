# SPDX-License-Identifier: BSD-2-Clause
"""Run under an isolated X display. All devices and installer calls are mocked."""
import os
import unittest
from unittest.mock import patch

from test_target import settings


@unittest.skipUnless(os.environ.get("DISPLAY"), "GTK tests require a display")
class WizardTests(unittest.TestCase):
    def setUp(self):
        from installer import Installer, storage, target
        disk = dict(name="ada0", size=64 * 2**30, description="Example disk", ident="test")
        for module, func, result in [
                (target, "interfaces", {"em0": False}),
                (target, "catalog", {n: ("1", n, True) for n in ("midnightbsd-desktop", "midnight-wm")}),
                (storage, "disks", [disk]), (storage, "install", None)]:
            mock = patch.object(module, func, return_value=result)
            self.addCleanup(mock.stop)
            self.install = mock.start()
        self.window = Installer()
        self.addCleanup(self.window.destroy)

    def test_review(self):
        w = self.window
        w.next.clicked()
        w.next.clicked()
        self.assertEqual(w.index, 1)
        w.selector.set_active(0)
        for _ in range(3):
            w.next.clicked()
        self.assertEqual(w.index, 4)
        data = settings()
        for key in ("user", "password", "root"):
            w.fields[key].set_text(data[key])
        w.next.clicked()
        self.assertEqual(w.index, 4)
        for key in ("password", "root"):
            w.fields[key + "_again"].set_text(data[key])
        for _ in range(3):
            w.next.clicked()
        self.assertEqual(w.index, 7)
        self.assertNotIn(data["password"], w.summary.get_text())
        self.assertFalse(w.next.get_sensitive())
        w.fields["confirm"].set_text("ada1")
        w.advance()
        self.assertFalse(w.next.get_sensitive())
        w.fields["confirm"].set_text("ada0")
        self.assertTrue(w.next.get_sensitive())
        w.back.clicked()
        w.next.clicked()
        self.assertFalse(w.next.get_sensitive())
        self.install.assert_not_called()
        with patch.object(w, "start_install") as start:
            w.fields["confirm"].set_text("ada0")
            w.next.clicked()
            self.assertEqual(start.call_args.args[0]["disk"], "ada0")
