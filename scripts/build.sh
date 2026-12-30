#!/usr/bin/env bash
# Build and test one program or all of them.
#   scripts/build.sh            everything
#   scripts/build.sh levee      Levee, the shared libraries and what its tests need
set -euo pipefail
cd "$(dirname "$0")/.."

apps=${1:-"puddle;pond;levee;lagoon"}
dir=build/${1:-all}
cmake -S . -B "$dir" -DCMAKE_BUILD_TYPE=Debug -DEZP2P_APPS="$apps"
cmake --build "$dir" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"

# the program's own tests, then the libraries' under it
if [ $# = 0 ]; then
  ctest --test-dir "$dir" --output-on-failure
else
  ctest --test-dir "$dir/apps/$1" --output-on-failure
  ctest --test-dir "$dir/libs" --output-on-failure
fi
