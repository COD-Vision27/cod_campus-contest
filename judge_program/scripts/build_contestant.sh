#!/usr/bin/env bash
set -euo pipefail

usage() {
  echo "Usage: $0 CONTESTANT_PROJECT [BUILD_DIR] [cmake --build options...]" >&2
}

if [[ $# -lt 1 ]]; then
  usage
  exit 2
fi

project_dir=$(realpath "$1")
shift
if [[ ! -f "$project_dir/CMakeLists.txt" ]]; then
  echo "contestant project has no CMakeLists.txt: $project_dir" >&2
  exit 2
fi

build_dir="$project_dir/build"
if [[ $# -gt 0 && "$1" != -* ]]; then
  build_dir=$(realpath -m "$1")
  shift
fi

cmake -S "$project_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Release
cmake --build "$build_dir" -j"$(nproc)" "$@"
echo "contestant project built in: $build_dir"
