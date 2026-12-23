#!/usr/bin/env bash
# Installs Home Assistant's test harness (Python 3.14). The harness leaves the
# versions of some libraries open; the second step sets them to the ones its
# Home Assistant release was made with.
set -euo pipefail
cd "$(dirname "$0")"

python -m pip install -r requirements.txt
constraints=$(python -c 'from importlib.resources import files; print(files("homeassistant") / "package_constraints.txt")')
python -m pip install -r requirements.txt -c "$constraints"
