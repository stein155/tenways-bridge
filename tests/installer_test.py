"""Host tests of the installer scripts, with placeholder firmware."""

import hashlib
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "installer"))

import build_site
import local_esphome_config


class InstallerTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.esphome = os.path.join(temp.name, "esphome")
        self.site = os.path.join(temp.name, "site")
        patcher = mock.patch.object(build_site, "ESPHOME", self.esphome)
        patcher.start()
        self.addCleanup(patcher.stop)

    def firmware(self, variant, kind):
        return f"{variant} {kind}".encode()

    def write_firmware(self, variants):
        for variant in variants:
            build_dir = os.path.join(self.esphome, ".esphome", local_esphome_config.build_path(variant), "build")
            os.makedirs(build_dir)
            for kind in ("factory", "ota"):
                with open(os.path.join(build_dir, f"firmware.{kind}.bin"), "wb") as f:
                    f.write(self.firmware(variant, kind))

    def test_site_has_every_variant(self):
        self.write_firmware(local_esphome_config.VARIANTS)
        build_site.build("v1.2.3", self.site)
        self.assertTrue(os.path.isfile(os.path.join(self.site, "index.html")))
        with open(os.path.join(self.site, "manifest.json"), encoding="utf-8") as f:
            manifest = json.load(f)
        self.assertEqual(manifest["version"], "v1.2.3")
        self.assertEqual([build["chipFamily"] for build in manifest["builds"]], ["ESP32", "ESP32-S3", "ESP32-C3"])
        for variant, build in zip(local_esphome_config.VARIANTS, manifest["builds"], strict=True):
            ota = self.firmware(variant, "ota")
            self.assertEqual(build["ota"]["md5"], hashlib.md5(ota).hexdigest())
            self.assertTrue(build["ota"]["release_url"].endswith("/v1.2.3"))
            for path, content in (
                (build["parts"][0]["path"], self.firmware(variant, "factory")),
                (build["ota"]["path"], ota),
            ):
                with open(os.path.join(self.site, path), "rb") as f:
                    self.assertEqual(f.read(), content)

    def test_missing_firmware_stops_the_build(self):
        self.write_firmware(["esp32"])
        with self.assertRaisesRegex(SystemExit, "Missing build output"):
            build_site.build("v1.2.3", self.site)

    def test_configurations_use_this_checkout(self):
        base = local_esphome_config.local_base()
        self.assertIn("type: local", base)
        self.assertNotIn("type: git", base)
        for variant, source in local_esphome_config.VARIANTS.items():
            config = local_esphome_config.install_config(variant, source)
            self.assertIn(f"!include {local_esphome_config.LOCAL_BASE}", config)
            self.assertNotIn(f"!include {local_esphome_config.BASE}\n", config)
            self.assertIn("!include update.yaml", config)
            self.assertIn(f"build_path: {local_esphome_config.build_path(variant)}", config)


if __name__ == "__main__":
    unittest.main()
