# Nestdaq Analyzer

Online analysis tools for the NestDAQ data acquisition system.

> **Status: under development.** The generic part (data format, DAQ health, per-channel monitor, file replay)
> and the E88 monitor build and are tested with generated data. The FairMQ device also builds and receives synthetic time frames over an isolated IPC channel. Live DAQ inputs remain untested.

## Documentation

| For | Read |
|---|---|
| Writing or changing analysis code: add a histogram or a module, run and test it locally, share the change (beginner friendly) | [docs/developing.md](docs/developing.md) · [日本語](docs/developing.ja.md) |
| The two input paths (file and live data stream) | [docs/online-input.md](docs/online-input.md) |

## What it does

NestDAQ assembles the data of the front-end modules (FEMs, for example HR-TDC and LR-TDC boards) into
time frames. The online analyzer reads these time frames and fills histograms that a shift member can watch
in a browser (THttpServer / JSROOT), together with warnings:

| Page | Contents |
|---|---|
| Summary | status per check (DAQ, channels, detectors, trigger, analyzer), list of warnings, time frames seen by the analyzer |
| DAQ | time frame flags, words per module and type, heartbeat delimiter flags, missing or repeated heartbeat frames, data rate per module |
| Channels/&lt;module&gt; | hit pattern, rate, reconstructed ToT and time within the heartbeat frame for every channel; hot and silent channels. ToT uses leading and trailing edges within one heartbeat and vetoes throttled channels; `raw_tot` retains the encoded width. Independent HR-TDC pair diagnostics retain the 500 ns window across consecutive heartbeat and time frames: `pair_dt` shows signed trailing minus leading time and `edge_kinds` counts pairs, unpaired words and throttling markers |
| E88/&lt;detector&gt; | (E88 only) one folder per plane, named as in the detector definition: SC1, SC2, MRPC, AC/SUM, AC/SUM_QTC, AC/AC1_CH, AC/AC2_CH, REFC/layer0, REFC/layer1, TRIG. Hit pattern (segment x side, down in the lower row), and for each side (`_up` and `_down` for two-ended planes, side 0 = up and 1 = down in the channel map) the hits before any coincidence, the ToT and the time relative to the nearest SC mean time, binned by segment and labelled with the channel names of the channel map; two-ended coincidences and t(up) - t(down) |
| E88/Trigger | (E88 only) T1 and B2TT record counts and rates, event id steps (B2TT record time - T1 and T1 - SC mean time are in DAQ/analysis) |
| DAQ/analysis | (E88 only) whether the noise lets the selections work: SC and MRPC pairs per time frame, the fraction of time frames that an SC and MRPC coincidence keeps (by window and over time), the rates of SC-OR, MRPC-OR and T1, the fraction of time frames with a T1, and the excess of the MRPC - SC pair time difference in a signal window over its sidebands (per second and as a running significance); also the distributions themselves: the mean time of an MRPC up/down pair minus that of an SC up/down pair (`mrpc_minus_sc_pair`, range `window.SC_MRPC`, default -200 to 200 ns), the time frames with an SC pair and an MRPC pair and with a coincidence inside `e88sw_mrpc` (`counts`, the selection of the SC and MRPC coincidence filter), T1 - SC mean time (`t1_minus_sc_meantime`) and B2TT record time - T1 (`b2tt_minus_t1`, range `b2tt_search`), and, to check the acceptance pattern of the matrix trigger, the SC counter against the MRPC strip for the pairs in the signal window (`sc_mrpc_correlation`), in the sidebands scaled to it (`sc_mrpc_correlation_sideband`) and their difference (`sc_mrpc_correlation_excess`, and without the MRPC strips whose count is more than `analysis_noisy_factor` (default 3) times the median over the strips: `sc_mrpc_correlation_quiet`, `sc_mrpc_correlation_excess_quiet`, the left-out strips are in the title; the SC axis runs over SC1 then SC2, the MRPC axis is plate * 8 + strip) |
| E88/SC pair TF | (E88 only) time frames with an SC up/down pair (the selection of the SC coincidence filter) and their fraction per second |
| DAQ/B2TT | (E88 only) records of the B2TT receiver: record types, trigger type, event kind, flags, local sequence steps (lost records), spill id and resynchronisation count over time, trigger records per spill, interval between trigger records, frame of the record relative to the time frame, error records per second |

The same monitor modules run on any input: a file written by the FileSink (`nda-replay`), or a FairMQ channel
of the running DAQ (`nda-online-monitor`). See [docs/online-input.md](docs/online-input.md).

## Layout

```
NestdaqAnalyzer/
├── CMakeLists.txt
├── core/
│   ├── format/        time frame parsing, TDC word decoding, FileSink reader (no ROOT, no FairMQ)
│   ├── monitor/       module interface, histogram registry, engine, warnings (ROOT)
│   ├── modules/       generic modules: DaqHealthModule, ChannelModule
│   └── util/          SHA-256 of input files (no ROOT, no FairMQ)
├── experiments/
│   └── e88/           E88 monitor: parameter files, B2TT records, E88Module
├── apps/              nda-replay (reads files, no FairMQ)
├── tools/             analyzer-dev.py: run your build next to a running DAQ, compare two analyses
├── devices/           nda-online-monitor (FairMQ device, built only when FairMQ is found)
├── test/              unit tests
├── docs/              online-input.md
├── external/
│   └── nestdaq-user-impl/   data format headers (git submodule, pinned)
├── NestdaqTFSlicer/, analyzer/   original devices (see below)
└── README.md
```

Experiment-specific modules live in `experiments/<experiment>/`. They are only active when their parameters are
given; their parameter files (detector definition, channel map, settings) are kept outside this repository.

## Build

Requirements: CMake 3.16 or newer, a C++17 compiler, ROOT with the `http` feature
(tested with ROOT 6.38 and gcc 14). FairMQ is only needed for the device.

```bash
git submodule update --init
cmake -S . -B build
cmake --build build -j
ctest --test-dir build        # unit tests
```

The test `e88_conformance` runs the conformance cases of the E88 parameter repository (its
`conformance/cases.txt`) through the parameter reader, and loads the indexes `2026nov/index.txt` (must load
without unassigned rows; warnings for channels not cabled are allowed) and `dummy/index.txt` (must load without
warnings). When present, the synthetic `conformance/matching-v2/index.txt` and `conformance/matching-e16trg/index.txt`
are also checked: offline-only matching
files must not alter monitor configuration or add warnings. The parameter repository is not part of this repository: give its location with `E88PARAM_DIR`; without it the test is reported as skipped.

```bash
E88PARAM_DIR=<parameter repository> ctest --test-dir build --output-on-failure
```

Executables are written to `build/bin/`. CMake options:

| Option | Default | Meaning |
|---|---|---|
| `NDA_BUILD_DEVICES` | `AUTO` | build `nda-online-monitor`: `AUTO` (if FairMQ is found), `ON`, `OFF` |
| `NDA_BUILD_LEGACY` | `OFF` | build the original devices (needs FairMQ and NestdaqUnpacker) |
| `NESTDAQ_UNPACKER_SRC_DIR` | (none) | `NestdaqUnpacker/src`, only for `NDA_BUILD_LEGACY` |
| `NESTDAQ_USER_IMPL_DIR` | `external/nestdaq-user-impl` | nestdaq-user-impl sources (data format headers) |
| `NDA_BUILD_TESTS` | `ON` | unit tests |

## Usage

```bash
# Process a file and write the histograms
build/bin/nda-replay --input run000123.dat --output monitor-run000123.root

# Watch a file that is still being written, serve the histograms on a port
build/bin/nda-replay --input run000124.dat --follow --http http:<port> --expect-fem <module IPs>
```

`nda-replay --help` lists all options (sampling, refresh interval, JSON summary, ...).

The page refreshes the displayed histograms every `--update` seconds (Monitoring is on when the page opens). Four buttons
at the top:

| Button | Effect |
|---|---|
| **Reset** (all browsers) | clears all histograms and counters of the program; they fill again from the next time frame. Everybody who looks at the page sees it |
| **Reset** (this browser only) | the page remembers the contents of the histograms when the button is pressed and shows the histograms counted from then on. The program and other browsers are not affected |
| **Undo browser reset** | shows the histograms as they are again |
| **Restart** | only with `--allow-restart`: `nda-replay` stops with exit status 75 so that the program that started it can start it again. Everybody sees it |

`nda-online-monitor` has no Restart button. The reset of one browser works on histograms that accumulate counts (hit
patterns, ToT, coincidences, counters). Histograms that show a current value (rates, the status) and the histograms against
run time are marked in the page (item field `_nda_instant`) and never changed. A browser reset ends by itself when the
program is reset or started again (every start and every Reset gives the histograms a new identifier, the object
`Control/generation`), and the page says so. It is kept only in the open tab: reloading the page forgets it. The reset of one
browser is done by a small script that the program serves to the page (`nda/browser-reset.mjs`, JSROOT 7); the server stays
read-only and executes no other commands or object methods. A histogram that shows a current value instead of counts must be marked with `HistRegistry::MarkInstant` when it is booked. The page answers while `--follow` waits for new data.

### Developing next to a running DAQ

`nda-replay` only reads the file, so several people can analyze the file of a running DAQ at the same time, each with a
build of their own branch, without touching the DAQ or the analyzer that the shift members watch. `tools/analyzer-dev.py`
does this without a browser and compares two analyses of the same run:

```bash
# one run (a run that is still being written is followed to its end); the results go to a new directory
tools/analyzer-dev.py run --data-dir <data-dir> --run <N> --out <new-dir> [--param <param-dir>/index.txt]
# the newest run file, then every newer one, until Ctrl-C; also serve the histograms on a loopback port of your own
tools/analyzer-dev.py run --data-dir <data-dir> --follow-new --out <new-dir> --http 127.0.0.1:<port>
# the same run analyzed by two builds: exit status 0 when the results are the same
tools/analyzer-dev.py compare <dir-A>/run<NNNNNN>.root <dir-B>/run<NNNNNN>.root
```

- `run` uses `build/bin/nda-replay` of this clone (`--exe` takes another build) and writes `runNNNNNN.root`,
  `runNNNNNN.json` (the summary), `analyzer-runNNNNNN.log` per run and `report.json` with the commands and the build: the
  executable's SHA-256 and, from the CMake build directory, the source commit, the branch and whether the clone has
  uncommitted changes. More `nda-replay` options go after `--` (for example `-- --max-frames 1000`).
- The analyzer runs with a lower CPU priority (`--nice`, default 10). `--out` must be a new directory outside the data
  directory, and `--http` only takes a loopback address that is free.
- `compare` takes two `.root` files (every histogram bin by bin; needs PyROOT) or two summary `.json` files (every number;
  file paths and run times are ignored). `--tolerance` sets a relative tolerance.
- A change of the analyzer is checked by analyzing a reference run with the analyzer in use and with your build and
  comparing the two: the histograms you did not mean to change must be the same.

To monitor one selected run with the personal server defaults, use the shell
wrapper from this clone:

```bash
bash tools/follow-run.sh 108 --check
bash tools/follow-run.sh 108
```

It selects `run000108.dat`, reads from the beginning and follows appended data,
keeps the web page available after EOF, and never switches to another run.
Stop the existing monitor on port 8091 first, or choose another port with
`NDA_PORT=8092 bash tools/follow-run.sh 108`. Each invocation creates a new result
directory under `monitor-output`. Defaults are the executable in this clone,
data in `/e88/w/eventdata`, and the parameter index
`/e88/u/aswe11/e88param-main/2026nov/index.txt`. `NDA_EXE`, `NDA_DATA_DIR`,
`NDA_PARAM_INDEX` and `NDA_OUTPUT_BASE` override those paths. Use `--help` for all
options. The SC and MRPC display-range overrides affect the T1 leading spectra;
they do not change either cluster matrix selection.

### Multi-word records

Some boards put records of several 64-bit words into their stream: a header word with its own 6-bit type and a
word count in bits 49:44, followed by payload words whose upper bits are arbitrary. Give their type with
`--record-type <type>` so that the payload is not read as TDC or delimiter words (the E88 monitor registers the
type of its B2TT records itself).

### E88 monitor

For each mapped MRPC channel, the E88 module books four distributions below `Channels/<IP>`:

| Folder | Quantity |
|---|---|
| `leading_minus_sc1_pair/chNN` | MRPC channel leading time minus SC1 pair mean time |
| `leading_minus_sc2_pair/chNN` | MRPC channel leading time minus SC2 pair mean time |
| `tot_vs_leading_minus_sc1_pair/chNN` | MRPC ToT versus the SC1 time difference |
| `tot_vs_leading_minus_sc2_pair/chNN` | MRPC ToT versus the SC2 time difference |

The `leading_minus_sc1_pair` and `leading_minus_sc2_pair` folders also contain overview canvases named
`MRPC0_U`, `MRPC0_D`, `MRPC1_U`, `MRPC1_D`, `MRPC2_U` and `MRPC2_D`, for the groups mapped to that IP.
Each canvas has four columns and two rows, with strip 0 through 7 from left to right across the top row,
then the bottom row. The E88 MRPC plane is module 0, layer 0: segments 0 through 7 belong to MRPC0,
8 through 15 to MRPC1 and 16 through 23 to MRPC2; side 0 is U and side 1 is D. An unmapped strip at that
IP leaves an empty pad. With the current mapping, MRPC0 and MRPC1 are below 192.168.10.30 and MRPC2 is
below 192.168.10.31. The canvases reference the individual histograms, update with the monitor, support
both global and browser local resets, and are saved alongside the histograms in the ROOT file.

For MRPC channels, these two folders also contain `chNN_t1` and `chNN_overlay`.
The overlay canvas draws the original `chNN` distribution in black and the T1
selected subset in red. The six MRPC overview canvases draw the same red overlay
on each channel pad. A combination is selected only when the same T1 satisfies
both `matrix_t1_sc` for `T1 - SC pair mean time` and `matrix_t1_mrpc` for
`T1 - MRPC channel leading time`. Each window defaults to `t1_search` when not
specified. Lower limits are included and upper limits are excluded. Selection
uses the individual MRPC hit, without requiring an opposite-side MRPC hit or
valid ToT. Multiple qualifying triggers do not duplicate a combination.
All three times must be available in the current input time frame; this overlay
does not join triggers across time frames. The original all-combination
histograms and ToT correlations retain their existing counts.

The same MRPC overview layout is available in `t1_minus_leading` and
`tot_vs_leading_minus_sc1_pair` / `tot_vs_leading_minus_sc2_pair`. Correlation pads
use a color map. The `t1_minus_leading` folder also contains SC summaries by side.
For non-MRPC planes with more than eight segments, summaries are split into blocks
of eight, named for example `SC1_U_seg00_07`. Pad positions follow segment number,
including blank positions for channels absent from that IP.

Every mapped detector channel also has a one dimensional reconstructed ToT histogram
at `Channels/<IP>/tot_channels/chNN`, with 240 bins from -10 to 50 ns (0.25 ns per bin). A valid
positive width is filled once per pulse, independently of T1 or SC coincidences;
widths of 50 ns or more enter overflow. This folder contains the same detector and
side summaries, including MRPC0 through MRPC2, SC, AC, REFC and trigger planes.
Individual histograms are listed in channel number order. All summaries share their
individual histogram objects and support live updates, saving and resets.

Mapped REFC channels have the same per-channel T1 and SC-reference timing plots and
ToT correlations as MRPC channels. The current map places twelve REFC channels on
192.168.10.35. Summary canvases in `t1_minus_leading`, both `leading_minus_scX_pair`
and both `tot_vs_leading_minus_scX_pair` folders use `REFC_layer0_U`, `REFC_layer0_D`,
`REFC_layer1_U` and `REFC_layer1_D`, with segments zero through two in the first three
pads. The existing `tot_channels` spectra and summaries retain their current binning.
REFC T1 ranges share `--t1-mrpc-range` and `--t1-bin-ns`; SC-reference ranges share
`window.SC_MRPC`. REFC does not contribute to MRPC pair or SC-MRPC coincidence counters.
All in-window REFC hit and SC-pair combinations are counted without a REFC opposite-side
coincidence requirement. ToT correlations require a positive reconstructed width.

AC SUM, SUM QTC, AC1 and AC2 channels use the same per-channel timing and correlation
folders. The current map puts all 48 AC channels on 192.168.10.34. Summary groups are
`AC_SUM_seg00_07`, `AC_SUM_seg08_15`, `AC_SUM_QTC_seg00_07`, `AC_SUM_QTC_seg08_15`,
`AC_AC1_CH` and `AC_AC2_CH`. Pads follow segment order, including channels whose
hardware numbers wrap at the end of a group. AC T1 ranges share `--t1-mrpc-range`
and `--t1-bin-ns`. AC SC-reference ranges use the existing detector time-window
settings: `window.AC` with per-plane overrides such as `window.AC_SUM_QTC`.
The current parameters specify -100 to 100 ns for AC and -100 to 300 ns for SUM QTC.
Every in-window AC hit and SC-pair combination is filled. Throttling vetoes suppress
ToT and ToT correlations while keeping leading-time entries. AC hits do not count
as MRPC coincidences. Existing channel ToT spectra remain -10 to 50 ns in 0.25 ns bins.

SC1 is detector SC, module 0, layer 0; SC2 is detector SC, module 1, layer 0. The existing SC pairing
algorithm matches up and down hits within each segment using `sc_pair_window` and averages their times.
Every resulting pair from every segment of the selected SC is a separate reference. Every MRPC leading hit
is combined with all such references in the same time frame whose difference is in the histogram range,
including the lower bound and excluding the upper bound. No T1, MRPC pair, or `e88sw_mrpc` coincidence is
required. Entries count combinations, including accidental combinations. These distributions do not carry
hits or pairs across time frames. Heartbeat offsets within a time frame are included.

The time range and binning match `E88/SC_MRPC/mrpc_minus_sc_pair`: `window.SC_MRPC` in the settings file,
default -200 to 200 ns with 400 bins. SC1 and SC2 references are kept separate, and channels are listed in
ascending channel number order. The horizontal axis of the two dimensional distributions is the time
difference; the vertical axis is that MRPC pulse's reconstructed ToT in ns, with 250 bins from -10 to 500 ns.
Only positive ToT values enter these correlations; hits without ToT still enter the one dimensional plots.
ToT values at or above 500 ns enter overflow. At the defaults the two new correlations together use about
1.6 MB per MRPC channel for bin contents. The time differences are uncorrected and ToT is not converted to
charge. These plots allow inspection of timing dependence on ToT without applying a time walk correction.

ToT is reconstructed for all channels as `t(next 0x0D) - t(0x0B)`: a leading
`0x0B` starts an interval and the next trailing `0x0D` on the same FEM and channel ends it. This software
pairing does not rename the protocol edge types or establish their physical polarity.
Edges are sorted by timestamp within each heartbeat frame. A repeated `0x0B` replaces
the pending start, and each `0x0D` closes at most one interval. No pairing crosses a
heartbeat frame boundary. Zero widths and channels with a throttling marker in that
heartbeat frame do not enter reconstructed ToT plots. This veto applies to the entire
channel within that heartbeat frame, including edges outside the marked interval.
Leading hits still enter timing distributions. There is no upper width cut;
large widths can enter overflow and can include accidental matches after lost edges.
Nonzero delimiter flags alone do not suppress pairing.

All detector and T1 timing remains based on `0x0B`, including SC pair means and
MRPC channel differences. Each ToT correlation attaches the reconstructed width to
the starting `0x0B` hit. A `0x0B` without a valid width still enters timing distributions.
Detector ToT plots, `Channels/<IP>/tot`, and both families of ToT correlations use the
reconstructed width. `Channels/<IP>/raw_tot` preserves the original nonzero encoded
ToT field for diagnostics. Generic `hit_pattern`, `rate`, `time_in_frame`, and
`edge_kinds` retain their original leading and trailing definitions. The input file and raw decoder
are unchanged. See [the edge storage note](docs/tdc-edge-storage.md).

`Channels/<IP>/edge_kinds` preserves the seven bins from main and adds throttling
markers at bins 8 through 11. Existing bin numbers and meanings remain unchanged.

| Bin | Meaning |
|---|---|
| 1 | leading |
| 2 | trailing |
| 3 | leading with zero encoded ToT |
| 4 | pair with leading first |
| 5 | pair with trailing first |
| 6 | leading without a partner |
| 7 | trailing without a partner |
| 8 | throttling T1 start (`0x19`) |
| 9 | throttling T1 end (`0x11`) |
| 10 | throttling T2 start (`0x1A`) |
| 11 | throttling T2 end (`0x12`) |

The pair diagnostics and `pair_dt` keep the original HR-TDC matching rules for
words without encoded ToT, including the 500 ns window and consecutive frame
matching. They do not fill `tot`: reconstructed ToT follows the rules above only.
A pair may therefore appear in the diagnostics without contributing to ToT, or
contribute to ToT without satisfying the diagnostic window. Diagnostic pairing
is not vetoed by throttling markers.
Here T1 and T2 identify throttling types, not the T1 trigger channel. Counts are
marker words per board, not throttled frames, durations, or lost hits. Multi-word
record payloads are excluded. `leading,
ToT = 0` is a subset of leading words with a zero encoded ToT field, not a count of
failed ToT reconstruction. Throttling counts do not change the ToT veto above.

Pulse widths are reconstructed lazily once per heartbeat frame and TDC kind during
each processed time frame, then shared by the generic channel and E88 modules.
The cache is discarded before processing the next time frame, including when the
reader reuses its input buffer. Pair diagnostics and histogram definitions are unchanged.

Overview canvases are painted when requested through the monitor HTTP server.
Analysis updates mark their contents as changed without painting every canvas.
Repeated requests reuse the painted layout until the contents change, and batch
requests prepare the requested canvases too. Reset invalidates the layouts, and
writing a ROOT file explicitly updates all canvases so saved plots remain current.
A plain THttpServer without the monitor request hook retains periodic canvas updates.

`DAQ/analysis/t1_sc_mrpc_cluster` is a separate matrix of two-ended SC and MRPC
pairs associated with each T1. Its overview is `t1_sc_mrpc_cluster_canvas`.
The X axis has 22 clusters shared by SC1 and SC2: segment IDs 0 and 1 from either
detector share cluster 0, IDs 2 and 3 share cluster 1, through ID 42 alone in
cluster 21. The cluster index is the integer part of `segment ID / 2`, with no
SC1 or SC2 offset. The Y axis has 12 clusters, four each for MRPC0,
MRPC1 and MRPC2, with adjacent strips paired in increasing order. A cluster is
active when either constituent segment in either SC detector has a valid
two-ended pair. Pairing and time cuts are applied to each detector hit before
grouping. SC1 and SC2 times are not averaged, and their ends are not paired across
detectors. Hits from both detectors in the same cluster share the existing
deduplication rule. The older `sc_mrpc_correlation` plots retain their separate
SC1 and SC2 counter axes.

The existing `sc_pair_window` and `mrpc_pair_window` define the two-ended pairs.
Settings `matrix_t1_sc` and `matrix_t1_mrpc` each take two limits in ns for
`T1 - pair mean time`, with the lower limit included and the upper limit excluded.
Each defaults to `t1_search`, normally `0 400`. These are association windows,
not a calibrated identification of which hardware input caused the trigger.
There is no ToT cut, SC-MRPC signal-window cut, noisy-strip removal or acceptance
mask on this matrix. Each active SC-MRPC cluster combination is counted once per
T1, even when several hits or both constituent segments contribute. One T1 can
fill several distinct cells, so the matrix integral need not equal the T1 count.

The matrix reuses the existing two-ended pairs, which are formed within one time
frame. Association of those pairs with T1 also spans consecutive time frames
when the mapped detector and T1 boards have aligned complete heartbeat coverage.
Only the required time-window tails are retained. Gaps prevent cross-frame
association; pending triggers are finalized with the available pairs at a gap or
end of run. Reset and a new run discard pending associations. Existing correlation
histograms retain their original selection and counting rules.

`DAQ/analysis/t1_sc_mrpc_cluster_tight` and `t1_sc_mrpc_cluster_tight_canvas`
provide a separate 22 by 12 matrix with the following fixed cuts in ns:

- `220 <= T1 - SC pair mean time < 260`.
- `-10 <= T1 - MRPC leading time < 700` for both ends of a matched MRPC pair.
- `-10 <= MRPC leading time - SC pair mean time < 70` for both ends of that same pair.

The same T1 and the same SC pair are used for all three conditions. Both MRPC
leading edges must pass individually; applying the cuts to their average or
accepting only one end would give a different selection. The existing SC and
MRPC two-ended coincidence definitions are retained, with no ToT requirement.
Each cluster combination is counted once per T1. These fixed cuts are independent
of `matrix_t1_sc` and `matrix_t1_mrpc`, which continue to control the original
matrix. The SC and MRPC-SC cuts already imply `150 < T1 - MRPC leading < 270` ns,
so the wider MRPC-T1 cut is explicitly checked but does not reject additional
pairs with these particular limits.

The tight matrix carries only the required SC and MRPC tails across consecutive
complete aligned detector and trigger frames. All eligible detector times precede
the T1, so each T1 is finalized when its frame is processed. Gaps, Reset and new
runs clear the carry state. The underlying two-ended pairs are still formed
within a time frame. Existing matrices and histograms retain their selection.

`DAQ/analysis/sc_mrpc_cluster_100ns` and `sc_mrpc_cluster_100ns_canvas` use the same
22 by 12 cluster axes without requiring T1. They reuse the two-ended SC and MRPC
pairs and require `-50 <= t(MRPC pair) - t(SC pair) < 50` ns, a total width of
100 ns. Each candidate pair is checked individually before any cluster grouping.
The first valid combination opens a counting interval at its SC mean time. SC
pairs in the next 100 ns share that interval, with its upper boundary excluded.
Each SC-MRPC cluster cell is filled once in the interval. Additional hits do not
extend the interval; the next valid SC time at or after its end opens a new one.
An SC pair without an MRPC match does not open an interval. The color scale counts
these intervals for each cell, not all hit pairs and not T1 triggers.

Detector pairs can be associated across consecutive complete time frames with
aligned SC and MRPC board coverage. The trigger board is not required for this
association. A pending SC tail waits until its positive 50 ns search range is
covered, and the interval mask survives frame boundaries. Gaps prevent association
across missing data; pending SC pairs are finalized with available MRPC pairs at
a gap or end of run. Reset and new runs clear the interval and pending pairs.
As with the T1 matrix, the underlying two-ended pairs are formed within each time
frame. There is no acceptance mask, ToT cut or noisy-strip removal on this matrix.

Use `--matrix2d-file FILE` to overlay the HUL acceptance boundary on all three
cluster matrices and their canvases. The file is read once at startup and its
path and SHA-256 are recorded with the other parameters. The overlay consists
only of orange lines along exposed cell edges, including holes or disconnected
regions. It does not filter hits or change histogram counts. Reset and a new
run restore the boundary; no selection text, statistics or legend is added.

The file uses 28 TOF blocks of 64 ordered `SCHnn 0|1` rows. TOF means MRPC and
SCH means SC. These are HUL input channel labels, already representing clusters;
they must not be divided by two again. SC clusters 0 through 21 map to SCH
`1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,0,17,18,19,20,21,22`, and MRPC clusters
0 through 11 map to TOF `1,2,3,4,5,6,7,8,9,10,11,12`. An enabled cell outside
these mappings is an error. Without this option no boundary is drawn.

The selected-run launcher accepts the file through `NDA_MATRIX2D_FILE`:

```bash
NDA_MATRIX2D_FILE=/e88/u/e88daq/work/e88daq/hul/mtx/param/v2/matrix2d_1bin.txt \
  bash tools/follow-run.sh 108
```

For `tools/analyzer-dev.py run`, pass `--matrix2d-file FILE` after its `--`
separator. The FairMQ monitor accepts the same `--matrix2d-file` option.

`tools/follow-latest.sh` follows the newest nonempty run file and starts a new
analyzer when the latest file changes. It retains the server launcher defaults,
including source directory `/e88/u/aswe11/e88nestdaq` and port 8091. It enables
the above server matrix file by default and passes the boundary option to every
run and browser-requested restart. Override the file with `NDA_MATRIX2D_FILE`,
or set it to an empty string to disable the overlay. `--check` validates the
paths and executable options without starting an analyzer. It also works while
waiting for the first run file. Use `NDA_REPO` for a different source checkout.

To print a run range as a terminal table, build `nda-t1-rate` and run:

```bash
cmake --build build --target nda-t1-rate -j4
bash tools/t1-run-rates.sh 160 172
```

The endpoints are inclusive. The columns are `Run`, `T1 count`, `Analyzed s`,
`Rate Hz`, `File done`, and `Data check`. The wrapper uses the same data and parameter directory
defaults as the personal launchers; `NDA_DATA_DIR`, `NDA_PARAM_INDEX`, `NDA_REPO`
and `NDA_T1_RATE_EXE` override them. For a different setup, invoke the executable
with `--data-dir` and `--param`, or explicit `--detector-def` and `--channel-map`.

Each run selects its own channel map. The scanner reads the original file from
the beginning, counts leading edges of the channel named `T1`, and skips other
FEM payloads. It does not construct histograms, apply coincidence or ToT cuts,
or change existing monitor outputs. Large run files still take time to scan.

`Analyzed s` is the number of valid T1 heartbeat intervals multiplied by
0.000524288 seconds, including intervals with zero T1 hits. `Rate Hz` is T1
count divided by this exposure. It is the average over recorded T1 intervals,
not a spill-on rate or a whole-run wall-clock average when intervals are missing.
The scanner does not use the old summary `run_seconds` or the time-histogram
bin contents, so TF ID mode, out-of-order TFs and histogram bin expansion do not
inflate its time denominator. Existing monitor histograms remain unchanged.

`File done` is `YES` when the FileSink header and trailer are present and the
file was read completely without changing during the scan. `NO` marks a file
that changed, was truncated or was interrupted; `UNKNOWN` means the stream
ended without enough completion evidence. `Data check` is independent of this:
`CHECK` marks detected gaps, duplicates, invalid frames, missing T1 subframes,
incomplete TFs, nonzero heartbeat flags or record overruns. `OK` only means none
of these conditions was detected in the scanned data. Nonzero flags are reported
without assuming their hardware meaning. Missing files and errors have their
own rows with `N/A` values. Invalid heartbeat timing, truncated records or
duplicate heartbeats suppress the rate. Diagnostics go to stderr; the complete
table follows on stdout. Ctrl-C stops after the current time frame and prints
the scanned prefix with `File done NO`.

The E88 module also books `Channels/<IP>/t1_minus_leading/chNN` for every mapped SC, MRPC, REFC and AC channel.
These are one dimensional distributions of T1 leading time minus the individual channel leading time in ns.
Every combination in the configured range is counted once, including hits without ToT and hits without an
opposite side coincidence. Positive values mean the detector hit arrived before T1. Counts are combinations,
not events. The channel named `T1` in the channel map supplies the reference; a missing T1 mapping produces a warning.

The matching two dimensional distributions are `Channels/<IP>/tot_vs_t1_minus_leading/chNN`.
The horizontal axis is `T1 - leading time [ns]` in both distributions. The vertical axis of the two dimensional
distribution is `ToT [ns]`, with 250 bins from -10 to 500 ns, matching the detector ToT plots. It uses the same
T1 and hit combinations but requires a positive ToT reconstructed from the edge pair. Hits without ToT remain
in the one dimensional distribution only. ToT values at or above 500 ns go into overflow. There is no additional
ToT window or opposite side coincidence cut. Both folders list channels in ascending channel number order.
The time axes share the options below. At the defaults each two dimensional histogram uses about 4 MB for bin
contents, scaling with the number of mapped SC, MRPC, REFC and AC channels and the number of time bins.

Both `nda-replay` and `nda-online-monitor` accept:

| Option | Default | Meaning |
|---|---|---|
| `--t1-sc-range MIN:MAX` | `-1000:1000` | SC time difference range in ns |
| `--t1-mrpc-range MIN:MAX` | `-1000:1000` | MRPC time difference range in ns |
| `--t1-bin-ns WIDTH` | `1` | Bin width in ns for both ranges |

The lower bound is included and the upper bound is excluded. The bin width must divide both ranges into
an integer number of bins, from 1 to 20000. Absolute range limits must be below one heartbeat frame,
524288 ns. These are monitor options and do not change the shared parameter files or existing coincidence windows.
The effective options are logged and saved in `e88_parameters` in the ROOT file and in the E88 JSON summary.

Times include heartbeat frame offsets. Combinations can cross a time frame boundary when the T1 board and
the detector board cover the same consecutive heartbeat range on both sides of that boundary. Only the final
window of copied timestamps is retained. Sampling gaps, malformed inputs, missing or nonconsecutive heartbeat
coverage, incomplete or timed out frames, run changes and global resets break that history. Combinations of
available hits within the current time frame are still counted. Data dropped before reception cannot be recovered.
Missing or mismatched board coverage therefore makes boundary counts incomplete. No buffer is retained after a run.

Use the same input and `--max-frames` as your reference run when comparing results. For example:

```bash
build/bin/nda-replay --input <run file> --param <parameter index> --max-frames 5000 \
  --t1-sc-range -1000:1000 --t1-mrpc-range -1000:1000 --t1-bin-ns 1 \
  --http http:127.0.0.1:8091 --keep-alive --output <new output file>
```

```bash
build/bin/nda-replay --input run000123.dat --param <param dir>/index.txt --http http:<port>
# while the cabling is not fixed (channel-map rows with '-' in fem_ip and ch)
build/bin/nda-replay --input run000123.dat --param <param dir>/index.txt --e88-allow-unassigned
# or give the files one by one
build/bin/nda-replay --input run000123.dat --detector-def detectors.txt --channel-map channel-map.txt --settings settings.txt
```

The parameter files are kept in a separate parameter repository, whose `FORMAT.md` (version 1) is the
specification; the reader in `experiments/e88/Params.cc` follows it and is checked against the repository's
conformance cases (see Build). Summary of the formats (whitespace separated text, `#` starts a comment,
`#!` lines are directives, a double-quoted string is one field):

| File | Header | Columns |
|---|---|---|
| detector definition | `#! format detector_def v1` | `detector module layer n_segment n_side edges [description]` |
| channel map | `#! format channel_map v1`, `#! valid_runs <first> <last>` | exactly `fem_ip ch detector module layer segment side name` |
| settings | `#! format settings v1` | `key value [value ...]` |
| parameter index | `#! format param_index v1`, `#! run_series <name>` | exactly `kind first_run last_run required file` |

Rules that make a file fail to load:

- every file: an integer column (run numbers, `module`, `layer`, `segment`, `side`, `n_segment`, `n_side`, `ch`
  and the parts of `fem_ip`) that is not decimal or has a leading zero (`010`, `0x3`); a directive given twice.
  Values in the settings may be hexadecimal (`0x2b`).
- detector definition: `detector` other than `SC`, `MRPC`, `AC`, `TRIG`, `REFC`; `module`, `layer` outside 0-255;
  `n_side` other than 1 or 2; `edges` other than `LT` or `L`; the same (detector, module, layer) twice.
- channel map: `fem_ip` not a dotted IPv4 address (no hexadecimal); `ch` outside 0-63; (detector, module,
  layer) not in the definition or segment/side outside it; duplicate (`fem_ip`, `ch`), logical channel or
  `name`. A row with `-` in both `fem_ip` and `ch` is an unassigned channel: it is skipped only with
  `--e88-allow-unassigned` (the number of skipped rows is reported and shown as a warning); a `-` in only one
  of the two columns is always an error.
- parameter index: run ranges outside 0-999999; `required` other than `yes` or `no`; overlapping run ranges
  of one kind (anywhere in the index, not only at the selected run); `detector_def` or `channel_map` rows that
  are not `required yes`; a run that is not covered by the rows of a kind that has a `required yes` row. Kinds other than
  `detector_def`, `channel_map` and `settings` (calibrations) are not used by the monitor.
  `matching_profile`, `matching_run`, `matching_e16trg_profile` and `matching_e16trg_run` are known offline-only
  kinds: their payloads are not opened,
  and the selected detector definition, map and settings remain unchanged.

Warnings (the files load, the warning is printed and shown on the Summary page): (segment, side) of the
definition missing from the channel map, unassigned rows, unknown setting keys, unknown index kinds.

Settings used by the monitor: `tdc_lsb_ns`, `b2tt_data_type`, `sc_pair_window`, `mrpc_pair_window`,
`t1_search`, `b2tt_search` and `window.<detector>` (range of the time relative to the SC mean time). A plane can have a range
of its own: `window.<folder>` with the folder below `E88/` written with `_` for `/` (for example `window.AC_SUM_QTC` for
`AC/SUM_QTC`) is used instead of `window.<detector>`. A hit outside the range is counted only in the overflow bins.
`analysis_noisy_factor` (default 3) sets which MRPC strips the `_quiet` correlations leave out. `analysis_signal` (default `-10 6`) and `analysis_sideband` (default `20 60`, used on both sides) are the windows [ns] of the MRPC - SC pair
time difference for `DAQ/analysis`; the sidebands are scaled to the width of the signal window. `e88sw_mrpc` (default +-100 ns when absent) is the window of the
coincidence in `DAQ/analysis/pass_fraction_vs_time`. The OR rates need channels named `SC-OR` and `MRPC-OR` in the channel map (T1 needs `T1`).
`t1_window` and `e88sw_dead` are known keys that the monitor does not use.
The channel named `T1` is the E88 trigger. Times are formed within one time frame, so coincidences that
straddle two time frames are lost (T1 and B2TT records are matched across time frames).

The files that were read are recorded with their SHA-256: printed at start-up (`E88 parameters file <kind>
<path> sha256 <hex>`), written to the `--summary-json` output (`e88_parameters`) and stored as the TNamed
`e88_parameters` in the histogram file (`--output`, or `--output-dir` of the device).

## Notes

- Include the nestdaq-user-impl headers only through `core/format/NestdaqHeaders.hh`:
  `TimeFrameHeader.h` sets `#pragma pack(2)` without restoring it, which also packs standard library
  classes declared afterwards and crashes at run time.
- The time unit of the raw TDC fields is assumed so that the field spans one heartbeat frame
  (high resolution: 2^-10 ns, low resolution: 1 ns). This is not yet confirmed with real data.

## Original devices

The first version of this repository provided two devices, kept until the new modules replace them:

* **NestdaqTFSlicer**: library for unpacking time frames and slicing data (`TFSlicerUnpacker`, `UnpackTdc`).
* **analyzer**: `OnlineAnalysisSlicer` (reads sliced time frames and creates histograms) and
  `OnlineAnalysisTFBuilder` (online event builder and analysis node).

They need FairMQ, ROOT, Boost and NestdaqUnpacker. Build them with
`cmake -S . -B build -DNDA_BUILD_LEGACY=ON -DNESTDAQ_UNPACKER_SRC_DIR=<path>/NestdaqUnpacker/src`.
Note that `UnpackTdc.h` decodes the heartbeat word with the older field layout
(flags in bits 57:48, frame number in bits 39:24), while the current firmware puts the frame number in bits 23:0
and the flags in bits 55:40 (`AmQStrTdcData.h`, namespace `v1`).
