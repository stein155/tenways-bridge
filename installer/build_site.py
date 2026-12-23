"""Assemble the web installer site (GitHub Pages) from the built firmware.

Expects the firmware of every variant to be built already:
    python3 installer/local_esphome_config.py
    esphome -s project_version <version> compile esphome/.install-<variant>.yaml

Usage:
    python3 installer/build_site.py --version v1.2.0 [--out site]

esp-web-tools fetches the manifest and binaries with fetch(), and GitHub
release assets are not served with CORS headers, so everything is published
on the same Pages origin as the page itself. Installed bridges read the same
manifest: its ota entries are the updates they offer in Home Assistant.
"""

import argparse
import hashlib
import json
import os
import shutil

from local_esphome_config import ESPHOME, ROOT, VARIANTS, build_path

RELEASES = "https://github.com/stein155/tenways-bridge/releases/tag"

# Names of the chips as esp-web-tools and ESPHome know them.
CHIP_FAMILIES = {"esp32": "ESP32", "esp32s3": "ESP32-S3", "esp32c3": "ESP32-C3"}


def _copy_firmware(variant, kind, out_dir):
    """Copy one image into the site; returns its path there."""
    src = os.path.join(ESPHOME, ".esphome", build_path(variant), "build", f"firmware.{kind}.bin")
    if not os.path.isfile(src):
        raise SystemExit(f"[SITE] Missing build output: {src}")
    path = f"esphome/tenways-bridge-{variant}.{kind}.bin"
    dest = os.path.join(out_dir, path)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    shutil.copyfile(src, dest)
    return path


def _md5(path):
    with open(path, "rb") as f:
        return hashlib.md5(f.read()).hexdigest()


def _build_entry(variant, version, out_dir):
    factory = _copy_firmware(variant, "factory", out_dir)
    ota = _copy_firmware(variant, "ota", out_dir)
    return {
        "chipFamily": CHIP_FAMILIES[variant],
        "parts": [{"path": factory, "offset": 0}],
        "ota": {
            "path": ota,
            "md5": _md5(os.path.join(out_dir, ota)),
            "release_url": f"{RELEASES}/{version}",
        },
    }


def build(version, out_dir):
    if os.path.isdir(out_dir):
        shutil.rmtree(out_dir)
    os.makedirs(out_dir)

    shutil.copyfile(os.path.join(ROOT, "installer", "index.html"), os.path.join(out_dir, "index.html"))
    manifest = {
        "name": "Tenways Bridge",
        "version": version,
        "home_assistant_domain": "esphome",
        "new_install_prompt_erase": True,
        "builds": [_build_entry(variant, version, out_dir) for variant in VARIANTS],
    }
    with open(os.path.join(out_dir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    print(f"[SITE] Installer for {version} written to {out_dir}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", required=True)
    parser.add_argument("--out", default=os.path.join(ROOT, "site"))
    args = parser.parse_args()
    build(args.version, args.out)
