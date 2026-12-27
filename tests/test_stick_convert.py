#!/usr/bin/env python3
"""update.sh stick-convert: the old data-on-stick mode (build/kernel6/usb_storage.sh) made a system
on that stick that U-Boot-NG boots, in the sandbox of tests/test_kernel_packages.py:
- the USB kernel and the root file system of the release this Hub runs are fetched to the stick,
  checked against its manifest, and handed to usb_boot.sh convert (a fake that notes its arguments);
  the flash flags go;
- refused, with nothing changed, without the old mode, without U-Boot-NG, and when the release has
  no USB kernel or a file does not match the manifest.
"""

import hashlib
import json
import os
import pathlib
import re
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_kernel_packages as tkp  # noqa: E402

KERNEL = b"U" * 2048
ROOT = b"R" * 4096


class StickConvert(unittest.TestCase):
    def setUp(self):
        # the sandbox of the package commands (not its tests: composed, not inherited)
        self.k = tkp.KpkgCommands("test_install")
        self.k.setUp()
        self.addCleanup(self.k.tearDown)
        r = self.root = self.k.root
        self.harness = self.k.harness
        text = tkp.function_text(tkp.SCRIPT.read_text(), "do_stick_convert")
        text = re.sub(r"(?<![\w/.-])/(proc|cache|usr/lib/kernel6|usb)/", lambda m: f"{r}{m.group(0)}", text)
        h = self.harness.read_text()
        i = h.rindex('"$@"')
        self.harness.write_text(h[:i] + text + h[i:])
        # the old mode: the flag, the stick on /usb, U-Boot-NG in the flash
        (r / "cache/kernel6/usb-storage").write_text("1234-abcd\n")
        (r / "cache/kernel6/usb-missing").write_text("")
        (r / "usb/data/upper").mkdir(parents=True)
        (r / "proc/mounts").write_text("/dev/sda1 /usb ext4 rw,noatime 0 0\n")
        (r / "proc/cmdline").write_text("console=ttyS0,115200\n")
        (r / "proc/mtd").write_text('dev:    size   erasesize  name\nmtd1: 00050000 00010000 "u-boot-ng"\n')
        self.calls = r / "convert_calls"
        fake = r / "usr/lib/kernel6/usb_boot.sh"
        fake.write_text(f'echo "$*" >> "{self.calls}"\n'
                        f'cmp -s "$3" "{r}/serve/ota4/harmony-hub-usb.uImage" && '
                        f'cmp -s "$4" "{r}/serve/ota4/harmony-hub-rootfs.sqfs"\n')
        self.serve_usb()

    def serve_usb(self, kernel=KERNEL, listed=True):
        serve = self.root / "serve/ota4"
        self.k.serve(tkp.BUILD, root=ROOT)
        man = json.loads((serve / "manifest.json").read_text())
        (serve / "harmony-hub-rootfs.sqfs").write_bytes(ROOT)
        (serve / "harmony-hub-usb.uImage").write_bytes(kernel)
        if listed:
            man["files"]["kernel6/harmony-hub-usb.uImage"] = {"size": len(KERNEL), "md5": "0",
                                                              "sha256": hashlib.sha256(KERNEL).hexdigest()}
        (serve / "manifest.json").write_text(json.dumps(man, indent=2))

    def test_convert(self):
        res = self.k.run_it("do_stick_convert")
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        stick = self.root / "usb/.hng-convert"
        self.assertEqual(self.calls.read_text(),
                         f"convert main {stick}/harmony-hub-usb.uImage {stick}/harmony-hub-rootfs.sqfs\n")
        self.assertFalse((self.root / "cache/kernel6/usb-storage").exists())
        self.assertFalse((self.root / "cache/kernel6/usb-missing").exists())
        self.assertFalse(stick.exists(), "the downloads on the stick go")
        self.assertFalse((self.root / "tmp/ota_update.lock").exists())

    def assert_unchanged(self, res, why):
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(why, res.stdout)
        self.assertTrue((self.root / "cache/kernel6/usb-storage").exists())
        self.assertFalse((self.root / "usb/.hng-convert").exists())
        self.assertFalse((self.root / "tmp/ota_update.lock").exists())

    def test_refusals(self):
        (self.root / "proc/mtd").write_text('mtd2: 00050000 00010000 "kernel"\n')
        self.assert_unchanged(self.k.run_it("do_stick_convert"), "need U-Boot-NG")
        (self.root / "proc/mtd").write_text('mtd1: 00050000 00010000 "u-boot-ng"\n')
        (self.root / "proc/cmdline").write_text("console=ttyS0,115200 harmony.usb=main\n")
        self.assert_unchanged(self.k.run_it("do_stick_convert"), "nothing to convert")
        (self.root / "proc/cmdline").write_text("console=ttyS0,115200\n")
        (self.root / "proc/mounts").write_text("rootfs / rootfs rw 0 0\n")
        self.assert_unchanged(self.k.run_it("do_stick_convert"), "nothing to convert")
        self.assertFalse(self.calls.exists())

    def test_release_without_the_usb_kernel(self):
        self.serve_usb(listed=False)
        self.assert_unchanged(self.k.run_it("do_stick_convert"), "could not be fetched or checked")
        self.assertFalse(self.calls.exists())

    def test_kernel_not_matching_the_manifest(self):
        self.serve_usb(kernel=b"X" * 2048)
        self.assert_unchanged(self.k.run_it("do_stick_convert"), "could not be fetched or checked")
        self.assertFalse(self.calls.exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
