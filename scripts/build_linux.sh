#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build_dir="${NADIR_BUILD_DIR:-build}"
jobs="${NADIR_JOBS:-4}"
cmake -S . -B "$build_dir" -DCMAKE_BUILD_TYPE=Release -DNADIRSTATION_BUILD_PLUTO="${NADIR_BUILD_PLUTO:-ON}"
cmake --build "$build_dir" --parallel "$jobs" --target NadirStation NadirStation_RegionalProducts
printf 'Built: %s/bin/NADIR_Station\n' "$build_dir"
if [[ "${1:-}" == "--deb" ]]; then
    (cd "$build_dir" && cpack -G DEB)
fi
