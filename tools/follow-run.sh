#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: bash tools/follow-run.sh RUN [--check]

Read the selected run from the beginning and follow new data in that run.
The web page remains available after the run ends. No other run is selected.
Press Ctrl-C to stop the session.

Environment overrides:
  NDA_REPO          Analyzer source directory, default parent of this script
  NDA_EXE           Executable, default NDA_REPO/build/bin/nda-replay
  NDA_DATA_DIR      Data directory, default /e88/w/eventdata
  E88PARAM_DIR      Parameter repository, default /e88/u/aswe11/e88param-main
  NDA_PARAM_INDEX   Parameter index, default E88PARAM_DIR/2026nov/index.txt
  NDA_PORT          Loopback HTTP port, default 8091
  NDA_OUTPUT_BASE   Result directory, default NDA_REPO/monitor-output
  NDA_SC_RANGE      T1 leading SC display range, default -1000:1000
  NDA_MRPC_RANGE    T1 leading MRPC display range, default -1000:1000
  NDA_BIN_NS        T1 leading histogram bin width, default 1
  NDA_MATRIX2D_FILE HUL matrix boundary file, default no overlay

RUN is a decimal number from 0 through 999999. Leading zeros are accepted.
The check option validates the configuration without starting the analyzer.
EOF
}

if [[ ${1:-} == --help || ${1:-} == -h ]]; then
  usage
  exit 0
fi
if [[ $# -lt 1 || $# -gt 2 || ! $1 =~ ^[0-9]{1,6}$ || ( $# -eq 2 && $2 != --check ) ]]; then
  usage >&2
  exit 2
fi
run=$((10#$1))
printf -v run_label '%06d' "$run"
script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=${NDA_REPO:-$(cd -- "$script_dir/.." && pwd)}
exe=${NDA_EXE:-$repo/build/bin/nda-replay}
data_dir=${NDA_DATA_DIR:-/e88/w/eventdata}
param_dir=${E88PARAM_DIR:-/e88/u/aswe11/e88param-main}
param_index=${NDA_PARAM_INDEX:-$param_dir/2026nov/index.txt}
port=${NDA_PORT:-8091}
output_base=${NDA_OUTPUT_BASE:-$repo/monitor-output}
sc_range=${NDA_SC_RANGE:--1000:1000}
mrpc_range=${NDA_MRPC_RANGE:--1000:1000}
bin_ns=${NDA_BIN_NS:-1}
matrix2d_file=${NDA_MATRIX2D_FILE:-}
driver=$repo/tools/analyzer-dev.py
session=$output_base/run${run_label}-$(date +%Y%m%d-%H%M%S)-$$

command -v python3 >/dev/null || { printf '%s\n' 'Python 3 is required' >&2; exit 1; }
[[ -r "$driver" ]] || { printf 'Missing driver: %s\n' "$driver" >&2; exit 1; }
[[ -r "$param_index" ]] || { printf 'Missing parameter index: %s\n' "$param_index" >&2; exit 1; }
if [[ -n "$matrix2d_file" && ! -r "$matrix2d_file" ]]; then
  printf 'Missing matrix boundary file: %s\n' "$matrix2d_file" >&2
  exit 1
fi

python3 -B - "$driver" "$exe" "$data_dir" "$param_index" "$session" "$port" "$run" "$sc_range" "$mrpc_range" "$bin_ns" <<'PY'
import argparse
import importlib.util
import math
import os
import sys
from pathlib import Path

driver, exe, data, param, out, port, run, sc, mrpc, width = sys.argv[1:]
spec = importlib.util.spec_from_file_location('analyzer_dev', driver)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
filename = Path(data) / module.run_filename(int(run))
if not filename.is_file() or not os.access(filename, os.R_OK):
    raise SystemExit('Cannot read run file: ' + str(filename))
args = argparse.Namespace(exe=exe, data_dir=data, param=param, out=out, http='127.0.0.1:' + port)
module.check_run_args(args)
try:
    bin_ns = float(width)
    if not math.isfinite(bin_ns) or bin_ns <= 0:
        raise ValueError('bin width must be finite and positive')
    for value in (sc, mrpc):
        lo, hi = map(float, value.split(':'))
        bins = (hi - lo) / bin_ns
        if not all(map(math.isfinite, (lo, hi, bins))) or not lo < hi:
            raise ValueError('ranges must be finite and increasing')
        if max(abs(lo), abs(hi)) >= 524288 or not 1 <= bins <= 20000 or abs(bins - round(bins)) > 1e-8:
            raise ValueError('range limits must be below one heartbeat with 1 through 20000 whole bins')
except ValueError as error:
    raise SystemExit('Invalid T1 histogram configuration: ' + str(error))
print('Selected run file: ' + str(filename))
PY

printf 'Analyzer: %s\nParameters: %s\nResults: %s\nBrowser: http://127.0.0.1:%s/\n' \
  "$exe" "$param_index" "$session" "$port"
if [[ -n "$matrix2d_file" ]]; then
  printf 'Matrix boundary: %s\n' "$matrix2d_file"
fi
if [[ ${2:-} == --check ]]; then
  printf '%s\n' 'Configuration check passed'
  exit 0
fi

run_command=(python3 -B -u "$driver" run \
  --exe "$exe" \
  --data-dir "$data_dir" \
  --run "$run" \
  --out "$session" \
  --param "$param_index" \
  --http "127.0.0.1:$port" \
  --nice 10 \
  -- \
  --t1-sc-range "$sc_range" \
  --t1-mrpc-range "$mrpc_range" \
  --t1-bin-ns "$bin_ns" \
  --update 2 \
  --poll-ms 500)
if [[ -n "$matrix2d_file" ]]; then
  run_command+=(--matrix2d-file "$matrix2d_file")
fi
exec "${run_command[@]}"
