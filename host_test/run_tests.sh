#!/usr/bin/env bash
# Build and run the host tests on the PC (no board needed). Linux counterpart of run_tests.ps1.
# Usage:  ./host_test/run_tests.sh          (add --clean to rebuild from scratch)
# Uses the system gcc, not the ESP-IDF toolchain; only Unity is taken from IDF_PATH.
set -euo pipefail

src="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build="$src/build"
idf="${IDF_PATH:-$HOME/.espressif/v6.1.1/esp-idf}"

if [[ "${1:-}" == "--clean" ]]; then rm -rf "$build"; fi
[[ -d "$idf/components/unity" ]] || { echo "ESP-IDF not found at $idf (set IDF_PATH)" >&2; exit 1; }

# Configure on the first run only. /usr/bin/gcc on purpose: with ESP-IDF activated, a bare
# "gcc" could resolve to something else.
if [[ ! -f "$build/CMakeCache.txt" ]]; then
    cmake -S "$src" -B "$build" -DCMAKE_C_COMPILER=/usr/bin/gcc -DIDF_PATH="$idf"
fi
cmake --build "$build"

# Run the test program directly so every test's PASS/FAIL line is shown
"$build/host_test"
