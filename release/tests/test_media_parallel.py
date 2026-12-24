#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Exercise the media make graph and ISO scripts without building world.

Run with BMAKE=/path/to/bmake python3 release/tests/test_media_parallel.py.
Image tools are mocked; this does not produce bootable media.
On Linux set MEDIA_TEST_SH=bash for the existing install-boot.sh helper
(which uses BSD sh function names containing hyphens).
"""

import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import textwrap
import time
import unittest

RELEASE = Path(__file__).resolve().parents[1]


def executable(path, contents):
    path.write_text(textwrap.dedent(contents).lstrip())
    path.chmod(0o755)


def run(args, cwd, env, **kwargs):
    return subprocess.run(args, cwd=cwd, env=env, check=True,
                          timeout=30, **kwargs)


class MediaParallelTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.tools = self.root / "tools"
        self.tools.mkdir()
        self.env = dict(os.environ, PATH=str(self.tools) + os.pathsep
                        + os.environ["PATH"])
        # Linux has no BSD file flags. All fixture files are ordinary files.
        if not shutil.which("chflags"):
            executable(self.tools / "chflags", "#!/bin/sh\nexit 0\n")

    def test_make_graph(self):
        # Use the actual release Makefile, with prebuilt installer roots and
        # minimal make includes. Stub just the architecture image builders.
        work = self.root / "release"
        work.mkdir()
        shutil.copy(RELEASE / "Makefile", work)
        (work / "Makefile.inc1").touch()
        (work / "Makefile.vm").touch()
        (work / "scripts").mkdir()
        shutil.copy(RELEASE / "scripts/copy-media-tree.sh", work / "scripts")
        mk = self.root / "mk"
        mk.mkdir()
        (mk / "sys.mk").touch()
        (mk / "bsd.obj.mk").touch()
        arch = work / "amd64"
        arch.mkdir()
        executable(arch / "mkisoimages.sh", r'''
            #!/bin/sh
            set -eu
            test "$1" = -b
            case "$4" in disc1-disc1|bootonly-bootonly) ;; *) exit 1;; esac
            printf '%s\n' cd9660 > "$4/etc/fstab"
            sleep 1
            test "$(cat "$4/etc/fstab")" = cd9660
            cp "$4/etc/fstab" "$3"
            rm "$4/etc/fstab"
        ''')
        executable(arch / "make-memstick.sh", r'''
            #!/bin/sh
            set -eu
            case "$1" in disc1-memstick|bootonly-memstick) ;; *) exit 1;; esac
            printf '%s\n' ufs > "$1/etc/fstab"
            sleep 1
            test "$(cat "$1/etc/fstab")" = ufs
            cp "$1/etc/fstab" "$2"
            rm "$1/etc/fstab"
        ''')
        now = time.time()
        for f in ("base.txz", "kernel.txz", "packagesystem"):
            path = work / f
            path.touch()
            stamp = now - (30 if f != "packagesystem" else 20)
            os.utime(path, (stamp, stamp))
        for base in ("disc1", "bootonly"):
            stage = work / base
            (stage / "etc").mkdir(parents=True)
            (stage / "etc/fstab").write_text("original\n")
            (stage / "data").write_text("payload\n")
            (stage / "data").chmod(0o640)
            os.link(stage / "data", stage / "hardlink")
            (stage / "link").symlink_to("data")
            os.utime(stage, (now - 10, now - 10))
        run([os.environ.get("BMAKE", "bmake"), "-m", str(mk), "-j8",
             "TARGET=amd64", "TARGET_ARCH=amd64", "MACHINE=amd64",
             "MACHINE_ARCH=amd64", "OSRELEASE=Test", "VOLUME_LABEL=TEST",
             "NOPORTS=yes", "NOSRC=yes", "disc1.iso", "bootonly.iso",
             "memstick.img", "mini-memstick.img"], work, self.env)
        for base in ("disc1", "bootonly"):
            stage = work / base
            self.assertEqual((stage / "etc/fstab").read_text(), "original\n")
            self.assertEqual((work / (base + ".iso")).read_text(), "cd9660\n")
            for variant in (base, "memstick"):
                copy = work / f"{base}-{variant}"
                self.assertEqual((copy / "data").stat().st_ino,
                                 (copy / "hardlink").stat().st_ino)
                self.assertNotEqual((stage / "data").stat().st_ino,
                                    (copy / "data").stat().st_ino)
                self.assertEqual((copy / "data").stat().st_mode & 0o777, 0o640)
                self.assertEqual(os.readlink(copy / "link"), "data")
        for f in ("memstick.img", "mini-memstick.img"):
            self.assertEqual((work / f).read_text(), "ufs\n")

    def test_replace_existing_copy(self):
        source = self.root / "disc1"
        source.mkdir()
        (source / "data").write_text("first")
        command = ["sh", str(RELEASE / "scripts/copy-media-tree.sh"),
                   "disc1", "disc1-disc1"]
        run(command, self.root, self.env)
        dest = self.root / "disc1-disc1"
        (dest / "stale").touch()
        (source / "data").write_text("second")
        run(command, self.root, self.env)
        self.assertFalse((dest / "stale").exists())
        self.assertEqual((dest / "data").read_text(), "second")
        self.assertEqual((source / "data").read_text(), "second")

    def test_copy_writer_failure(self):
        source = self.root / "disc1"
        source.mkdir()
        (source / "data").write_text("payload")
        # Return an error after a complete tar stream: the reader will
        # succeed, but the writer's failure must still fail the copy.
        real_tar = shutil.which("tar")
        executable(self.tools / "tar", f'''#!/bin/sh
            if [ "$1" = -cf ]; then
                "{real_tar}" "$@"
                exit 1
            fi
            exec "{real_tar}" "$@"
        ''')
        result = subprocess.run(
            ["sh", str(RELEASE / "scripts/copy-media-tree.sh"),
             "disc1", "disc1-disc1"], cwd=self.root, env=self.env, timeout=30)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / "disc1-disc1").exists())
        self.assertEqual(list(self.root.glob("disc1-disc1.*")), [])

    def test_parallel_iso_temp_images(self):
        executable(self.tools / "makefs", r'''
            #!/usr/bin/env python3
            import pathlib, sys
            args = sys.argv[1:]
            out, root = map(pathlib.Path, args[-2:])
            if "cd9660" in args:
                label = next(x for x in args if x.startswith("label="))
                n = int(label.split("=")[1][1:])
                assert (root / "etc/fstab").read_text() == (
                    "/dev/iso9660/" + label.split("=")[1] +
                    " / cd9660 ro 0 0\n")
                out.write_bytes(bytes(32768 + n))
            else:
                out.write_bytes(b"esp")
        ''')
        executable(self.tools / "etdump", '''#!/bin/sh
            echo 'et_lba=1 et_sectors=2 et_platform=default'
            echo 'et_lba=1 et_sectors=2 et_platform=efi'
        ''')
        executable(self.tools / "stat", '''
            #!/usr/bin/env python3
            import os, sys
            print(os.path.getsize(sys.argv[-1]))
        ''')
        executable(self.tools / "mkimg", '''
            #!/usr/bin/env python3
            import os, pathlib, sys, time
            args = sys.argv[1:]
            n = int(args[args.index("--capacity") + 1]) - 32768
            out = pathlib.Path(args[args.index("-o") + 1])
            pathlib.Path("temp-" + str(n)).write_text(str(out))
            out.write_bytes(bytes([n]) * 32768)
            time.sleep(1)
            if os.environ.get("FAIL_MKIMG") == "yes":
                sys.exit(1)
        ''')
        for fixed in ("hybrid.img", "efi.img"):
            (self.root / fixed).write_text("untouched")
        builds = []
        for n, arch in enumerate(("amd64", "amd64", "amd64", "arm64",
                                  "arm64", "riscv", "riscv"), 1):
            stage = self.root / f"stage-{n}"
            (stage / "etc").mkdir(parents=True)
            (stage / "boot").mkdir()
            for name in ("loader.efi", "cdboot", "pmbr", "isoboot"):
                (stage / "boot" / name).write_text("fixture")
            builds.append((n, arch, stage))

        def build(item, fail=False):
            n, arch, stage = item
            env = dict(self.env, TARGET=arch,
                       FAIL_MKIMG="yes" if fail else "no")
            return subprocess.run(
                [os.environ.get("MEDIA_TEST_SH", "sh"),
                 str(RELEASE / arch / "mkisoimages.sh"), "-b",
                 f"T{n}", str(self.root / f"image-{n}.iso"), str(stage)],
                cwd=self.root, env=env, timeout=30, check=not fail)

        with concurrent.futures.ThreadPoolExecutor(max_workers=7) as pool:
            list(pool.map(build, builds))
        tempdirs = []
        for n, _, stage in builds:
            data = (self.root / f"image-{n}.iso").read_bytes()
            self.assertEqual(data[:32768], bytes([n]) * 32768)
            self.assertFalse((stage / "etc/fstab").exists())
            temp = Path((self.root / f"temp-{n}").read_text())
            self.assertFalse(temp.parent.exists())
            tempdirs.append(temp.parent)
        self.assertEqual(len(set(tempdirs)), len(builds))
        # A failure must also clean its private temporary images.
        self.assertNotEqual(build(builds[0], fail=True).returncode, 0)
        failed_temp = Path((self.root / "temp-1").read_text())
        self.assertFalse(failed_temp.parent.exists())
        for fixed in ("hybrid.img", "efi.img"):
            self.assertEqual((self.root / fixed).read_text(), "untouched")


if __name__ == "__main__":
    unittest.main()
