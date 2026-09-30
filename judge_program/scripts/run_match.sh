#!/usr/bin/env bash
set -uo pipefail

usage() {
  echo "Usage: $0 CONTESTANT_EXECUTABLE [vision_judge options...]" >&2
  echo "Set JUDGE_BIN to select another judge binary, for example build-hik/vision_judge." >&2
}

if [[ $# -lt 1 ]]; then
  usage
  exit 2
fi

contestant_input=$1
shift
if [[ ! -x "$contestant_input" ]]; then
  echo "contestant executable is missing or not executable: $contestant_input" >&2
  exit 2
fi
contestant_executable=$(realpath "$contestant_input")

project_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
if [[ -n "${JUDGE_BIN:-}" ]]; then
  judge_input=$JUDGE_BIN
elif [[ -x "$project_dir/build-hik/vision_judge" ]]; then
  judge_input="$project_dir/build-hik/vision_judge"
else
  judge_input="$project_dir/build/vision_judge"
fi
if [[ ! -x "$judge_input" ]]; then
  echo "judge executable is missing or not executable: $judge_input" >&2
  exit 2
fi
judge_executable=$(realpath "$judge_input")
runtime_dir="$project_dir/runtime"
prediction_path="$runtime_dir/predictions.csv"
shm_name=/school_vision_frame
judge_args=("$@")
for ((i = 0; i < ${#judge_args[@]}; ++i)); do
  if [[ "${judge_args[$i]}" == "--shm-name" && $((i + 1)) -lt ${#judge_args[@]} ]]; then
    shm_name=${judge_args[$((i + 1))]}
  fi
done
shm_path="/dev/shm/${shm_name#/}"

judge_pid=
contestant_pid=
cleanup() {
  if [[ -n "$contestant_pid" ]] && kill -0 "$contestant_pid" 2>/dev/null; then
    kill "$contestant_pid" 2>/dev/null || true
    wait "$contestant_pid" 2>/dev/null || true
  fi
  if [[ -n "$judge_pid" ]] && kill -0 "$judge_pid" 2>/dev/null; then
    kill "$judge_pid" 2>/dev/null || true
    wait "$judge_pid" 2>/dev/null || true
  fi
}
trap cleanup EXIT
trap 'exit 130' INT TERM

cd "$project_dir"
echo "judge executable: $judge_executable"
echo "contestant executable: $contestant_executable"
"$judge_executable" "$@" --runtime-dir "$runtime_dir" &
judge_pid=$!

for _ in {1..100}; do
  if [[ -e "$shm_path" ]]; then
    break
  fi
  if ! kill -0 "$judge_pid" 2>/dev/null; then
    wait "$judge_pid"
    exit $?
  fi
  sleep 0.05
done

if [[ ! -e "$shm_path" ]]; then
  echo "judge did not create $shm_name within 5 seconds" >&2
  exit 1
fi

"$contestant_executable" "$prediction_path" &
contestant_pid=$!

set +e
wait "$judge_pid"
judge_status=$?
set -e
judge_pid=
exit "$judge_status"
