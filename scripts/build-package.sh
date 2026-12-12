#!/bin/bash
# Build distribution packages (deb by default; add rpm with CPACK_GENERATOR).
set -eu
cd "$(dirname "$0")/.."
GENERATORS="${GENERATORS:-TGZ;DEB}"
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j"$(nproc)"
cd build-release
GENERATORS="$GENERATORS" cpack
echo "Packages written to $(pwd)"
