#!/usr/bin/env bash
set -euo pipefail

if [[ ${1:-} == --help || ${1:-} == -h ]]; then
  cat <<'EOF'
Usage: bash tools/t1-run-rates.sh FIRST_RUN LAST_RUN [analyzer options]

Print T1 counts and rates for the inclusive run range.
The original data are read without changing monitor results.

Environment overrides:
  NDA_REPO          Source directory, default parent of this script
  NDA_T1_RATE_EXE   Executable, default NDA_REPO/build/bin/nda-t1-rate
  NDA_DATA_DIR      Data directory, default /e88/w/eventdata
  E88PARAM_DIR      Parameter repository, default /e88/u/aswe11/e88param-main
  NDA_PARAM_INDEX   Parameter index, default E88PARAM_DIR/2026nov/index.txt
EOF
  exit 0
fi
script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=${NDA_REPO:-$(cd -- "$script_dir/.." && pwd)}
exe=${NDA_T1_RATE_EXE:-$repo/build/bin/nda-t1-rate}
data_dir=${NDA_DATA_DIR:-/e88/w/eventdata}
param_dir=${E88PARAM_DIR:-/e88/u/aswe11/e88param-main}
param_index=${NDA_PARAM_INDEX:-$param_dir/2026nov/index.txt}
[[ -x "$exe" ]] || { printf 'Build nda-t1-rate first: %s\n' "$exe" >&2; exit 1; }
exec "$exe" --data-dir "$data_dir" --param "$param_index" "$@"
