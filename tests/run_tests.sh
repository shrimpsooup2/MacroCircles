#!/usr/bin/env bash
# Build and run the core unit tests with the host compiler.
# Optionally set GDR_INCLUDE=/path/to/GDReplayFormat/include to cross-check against the reference GDR2 writer.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build-tests
CXX=${CXX:-g++}
EXTRA=()
if [[ -n "${GDR_INCLUDE:-}" ]]; then
    EXTRA+=(-DMC_HAVE_GDR -I"$GDR_INCLUDE")
fi
"$CXX" -std=c++20 -O2 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined \
    "${EXTRA[@]}" \
    tests/core_tests.cpp src/core/*.cpp -o build-tests/core_tests
./build-tests/core_tests
