"""Write the configurations of the web installer's firmware.

The install configurations pull the component from the main branch on GitHub,
which is what adopted devices should track. CI and release builds must compile
the component from the checked-out commit instead, so this writes copies that
use the local esphome/components directory and adds the firmware updates of
esphome/update.yaml.

Usage:
    python3 installer/local_esphome_config.py   # writes esphome/.install-<variant>.yaml
"""

import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ESPHOME = os.path.join(ROOT, "esphome")
BASE = "tenways-bridge.yaml"
LOCAL_BASE = ".install-base.yaml"

# Firmware variant -> its install configuration.
VARIANTS = {
    "esp32": BASE,
    "esp32s3": "tenways-bridge-s3.yaml",
    "esp32c3": "tenways-bridge-c3.yaml",
}

LOCAL_SOURCE = ["  - source:", "      type: local", "      path: components"]


def _read(name):
    with open(os.path.join(ESPHOME, name), encoding="utf-8") as f:
        return f.read()


def _write(name, text):
    with open(os.path.join(ESPHOME, name), "w", encoding="utf-8") as f:
        f.write(text)
    print(f"[ESPHOME] Wrote esphome/{name}")


def build_path(variant):
    """Build directory of a variant, relative to esphome/.esphome."""
    return f"build/tenways-bridge-{variant}"


def local_base():
    """The base configuration with the component from this checkout."""
    out, in_source, replaced = [], False, False
    for line in _read(BASE).splitlines():
        if line.strip() == "- source:" and not replaced:
            out.extend(LOCAL_SOURCE)
            in_source, replaced = True, True
            continue
        if in_source and line.startswith("      "):
            continue  # drop the git source settings
        in_source = False
        out.append(line)
    if not replaced:
        raise SystemExit(f"[ESPHOME] No external_components source found in {BASE}")
    return "\n".join(out) + "\n"


def install_config(variant, source):
    """The configuration of one variant: local base, updates, own build directory."""
    include = f"packages:\n  base: !include {BASE}\n"
    text = include if source == BASE else _read(source)
    if include not in text:
        raise SystemExit(f"[ESPHOME] {source} does not include {BASE}")
    text = text.replace(include, f"packages:\n  base: !include {LOCAL_BASE}\n  update: !include update.yaml\n")
    return f"{text}\nesphome:\n  build_path: {build_path(variant)}\n"


def main():
    _write(LOCAL_BASE, local_base())
    for variant, source in VARIANTS.items():
        _write(f".install-{variant}.yaml", install_config(variant, source))


if __name__ == "__main__":
    main()
