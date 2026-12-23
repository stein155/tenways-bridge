#!/usr/bin/env bash
# Builds and runs the host tests: the protocol code, the BLE hub against
# simulated displays, and the installer scripts. Needs Python, a C++17 compiler
# and mbedtls 2.28 or 3.x (Debian/Ubuntu: libmbedtls-dev, macOS: brew install
# mbedtls@3). Set MBEDTLS_PREFIX when mbedtls is not on the default paths.
set -euo pipefail

cd "$(dirname "$0")/.."
src=esphome/components/tenways
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT

if [ -z "${MBEDTLS_PREFIX:-}" ] && [ -d /opt/homebrew/opt/mbedtls@3 ]; then
    MBEDTLS_PREFIX=/opt/homebrew/opt/mbedtls@3
fi
flags=(-std=c++17 -g -Wall -Wextra -Werror "-fsanitize=address,undefined" -fno-sanitize-recover=all "-I$src")
if [ -n "${MBEDTLS_PREFIX:-}" ]; then
    flags+=("-I$MBEDTLS_PREFIX/include" "-L$MBEDTLS_PREFIX/lib")
fi

c++ "${flags[@]}" tests/protocol_test.cpp "$src"/{protocol,crypto,handshake}.cpp -lmbedcrypto -o "$out/protocol-test"
"$out/protocol-test"

c++ "${flags[@]}" -Itests/stubs -DUSE_ESP32 -DUSE_BUTTON -DUSE_TIME \
    tests/hub_test.cpp "$src"/*.cpp -lmbedcrypto -o "$out/hub-test"
"$out/hub-test" "$@"

python3 tests/installer_test.py
