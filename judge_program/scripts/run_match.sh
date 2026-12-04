#!/usr/bin/env bash
set -uo pipefail

usage() {
  echo "Usage: $0 CONTESTANT_EXECUTABLE [vision_judge options...]" >&2
  echo "Set JUDGE_BIN to select another judge binary, for example build-hik/vision_judge." >&2
  echo "Set CONTESTANT_CWD to the contestant's working directory for relative asset paths." >&2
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
contestant_cwd=$project_dir
if [[ -n "${CONTESTANT_CWD:-}" ]]; then
  if ! contestant_cwd=$(CDPATH= cd -- "$CONTESTANT_CWD" && pwd -P); then
    echo "cannot use contestant working directory: $CONTESTANT_CWD" >&2
    exit 2
  fi
fi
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
shm_name=/school_vision_frame
verbose=0
judge_args=("$@")
for ((i = 0; i < ${#judge_args[@]}; ++i)); do
  if [[ "${judge_args[$i]}" == "--shm-name" && $((i + 1)) -lt ${#judge_args[@]} ]]; then
    shm_name=${judge_args[$((++i))]}
  elif [[ "${judge_args[$i]}" == "--runtime-dir" && $((i + 1)) -lt ${#judge_args[@]} ]]; then
    runtime_dir=${judge_args[$((++i))]}
  elif [[ "${judge_args[$i]}" == "--verbose" ]]; then
    verbose=1
  elif [[ "${judge_args[$i]}" == "--quiet" ]]; then
    verbose=0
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

cd -- "$project_dir" || exit 1
runtime_dir=$(realpath -m -- "$runtime_dir") || exit 1
prediction_path="$runtime_dir/predictions.csv"
if ((verbose)); then
  echo "judge executable: $judge_executable"
  echo "contestant executable: $contestant_executable"
  echo "contestant working directory: $contestant_cwd"
  echo "predictions file: $prediction_path"
fi
"$judge_executable" "$@" --runtime-dir "$runtime_dir" &
judge_pid=$!

for _ in {1..100}; do
  if [[ -s "$shm_path" ]]; then
    break
  fi
  if ! kill -0 "$judge_pid" 2>/dev/null; then
    wait "$judge_pid"
    exit $?
  fi
  sleep 0.05
done

if [[ ! -s "$shm_path" ]]; then
  echo "judge did not initialize $shm_name within 5 seconds" >&2
  exit 1
fi

(
  if ((!verbose)); then exec >/dev/null; fi
  cd -- "$contestant_cwd" && exec "$contestant_executable" "$prediction_path"
) &
contestant_pid=$!

while kill -0 "$judge_pid" 2>/dev/null; do
  if ! kill -0 "$contestant_pid" 2>/dev/null; then
    wait "$contestant_pid"
    contestant_status=$?
    contestant_pid=
    if ((contestant_status != 0)); then
      echo "contestant exited with status $contestant_status; stopping the judge" >&2
      exit "$contestant_status"
    fi
    if ((verbose)); then echo "contestant exited while the judge is still running" >&2; fi
    break
  fi
  sleep 0.1
done

wait "$judge_pid"
judge_status=$?
judge_pid=
exit "$judge_status"
