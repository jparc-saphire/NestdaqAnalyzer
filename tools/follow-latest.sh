#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: bash follow-latest.sh [--check]

Follow the latest nonempty runNNNNNN.dat and switch when another run becomes latest.
Latest means the most recently modified matching file.
Each selected file is read from its beginning and followed as it grows.
The web page stays available after the file ends until another run starts.
Press Ctrl-C to stop this session.

Environment overrides:
  NDA_REPO          Analyzer source directory
  NDA_EXE           Built nda-replay executable
  NDA_DATA_DIR      Directory containing runNNNNNN.dat files
  E88PARAM_DIR      Parameter repository directory
  NDA_PARAM_INDEX   Parameter index file
  NDA_PORT          Loopback HTTP port, default 8091
  NDA_OUTPUT_BASE   Parent directory for session results
  NDA_SC_RANGE      SC time difference range, default -1000:1000
  NDA_MRPC_RANGE    MRPC time difference range, default -1000:1000
  NDA_BIN_NS        Histogram bin width, default 1
  NDA_MATRIX2D_FILE HUL matrix boundary file, empty disables the overlay

The default matrix boundary file is
/e88/u/e88daq/work/e88daq/hul/mtx/param/v2/matrix2d_1bin.txt.

--check validates the configuration without starting an analyzer or writing results.
EOF
}

check_only=false
case "${1:-}" in
  --help|-h) usage; exit 0 ;;
  --check) check_only=true ;;
  "") ;;
  *) usage >&2; exit 2 ;;
esac
if (( $# > 1 )); then
  usage >&2
  exit 2
fi

repo=${NDA_REPO:-/e88/u/aswe11/e88nestdaq}
exe=${NDA_EXE:-$repo/build/bin/nda-replay}
data_dir=${NDA_DATA_DIR:-/e88/w/eventdata}
param_dir=${E88PARAM_DIR:-/e88/u/aswe11/e88param-main}
param_index=${NDA_PARAM_INDEX:-$param_dir/2026nov/index.txt}
port=${NDA_PORT:-8091}
output_base=${NDA_OUTPUT_BASE:-$repo/monitor-output}
sc_range=${NDA_SC_RANGE:--1000:1000}
mrpc_range=${NDA_MRPC_RANGE:--1000:1000}
bin_ns=${NDA_BIN_NS:-1}
matrix2d_file=${NDA_MATRIX2D_FILE-/e88/u/e88daq/work/e88daq/hul/mtx/param/v2/matrix2d_1bin.txt}
driver=$repo/tools/analyzer-dev.py
session=$output_base/session-$(date +%Y%m%d-%H%M%S)-$$

command -v python3 >/dev/null || { printf '%s\n' 'Python 3 is required' >&2; exit 1; }
[[ -r "$driver" ]] || { printf 'Missing driver: %s\n' "$driver" >&2; exit 1; }
[[ -x "$exe" ]] || { printf 'Missing executable: %s\n' "$exe" >&2; exit 1; }
[[ -r "$param_index" ]] || { printf 'Missing parameter index: %s\n' "$param_index" >&2; exit 1; }
if [[ -n "$matrix2d_file" && ( ! -f "$matrix2d_file" || ! -r "$matrix2d_file" ) ]]; then
  printf 'Missing matrix boundary file: %s\n' "$matrix2d_file" >&2
  exit 1
fi
[[ -d "$data_dir" && -r "$data_dir" && -x "$data_dir" ]] || {
  printf 'Cannot read data directory: %s\n' "$data_dir" >&2
  exit 1
}
help_text=$("$exe" --help)
[[ "$help_text" == *--t1-sc-range* && "$help_text" == *--t1-mrpc-range* && "$help_text" == *--t1-bin-ns* ]] || {
  printf '%s\n' 'Rebuild nda-replay with the T1 leading histogram changes first' >&2
  exit 1
}

if [[ -n "$matrix2d_file" && "$help_text" != *--matrix2d-file* ]]; then
  printf '%s\n' 'Rebuild nda-replay with matrix boundary support first' >&2
  exit 1
fi

python3 - "$driver" "$exe" "$data_dir" "$param_index" "$session" "$port" "$sc_range" "$mrpc_range" "$bin_ns" <<'PY'
import argparse
import importlib.util
import math
import sys

driver, exe, data, param, out, port, sc, mrpc, width = sys.argv[1:]
spec = importlib.util.spec_from_file_location('analyzer_dev', driver)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
args = argparse.Namespace(exe=exe, data_dir=data, param=param, out=out, http='127.0.0.1:' + port)
module.check_run_args(args)
try:
    bin_ns = float(width)
    if not math.isfinite(bin_ns) or bin_ns <= 0:
        raise ValueError('bin width must be finite and positive')
    for value in (sc, mrpc):
        lo, hi = map(float, value.split(':'))
        count = (hi - lo) / bin_ns
        if not all(map(math.isfinite, (lo, hi, count))) or not lo < hi:
            raise ValueError('range must be finite and increasing')
        if max(abs(lo), abs(hi)) >= 524288 or not 1 <= count <= 20000 or abs(count - round(count)) > 1e-8:
            raise ValueError('range limits must be below one heartbeat and width must give 1 to 20000 whole bins')
except ValueError as error:
    raise SystemExit('Invalid T1 histogram configuration: ' + str(error))
latest = module.newest_run(data)
print('Initial run: ' + (f'{latest:06d}' if latest is not None else 'none yet, waiting for a run file'))
PY

printf 'Analyzer: %s\nData: %s\nParameters: %s\nResults: %s\nBrowser: http://127.0.0.1:%s/\n' \
  "$exe" "$data_dir" "$param_index" "$session" "$port"
printf 'T1 ranges in ns: SC %s, MRPC %s, bin %s\n' "$sc_range" "$mrpc_range" "$bin_ns"
if [[ -n "$matrix2d_file" ]]; then
  printf 'Matrix boundary: %s\n' "$matrix2d_file"
fi
if "$check_only"; then
  printf '%s\n' 'Configuration check passed'
  exit 0
fi

run_command=(python3 -u "$driver" run \
  --exe "$exe" \
  --data-dir "$data_dir" \
  --follow-new \
  --out "$session" \
  --param "$param_index" \
  --http "127.0.0.1:$port" \
  --nice 10 \
  --poll 2 \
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
