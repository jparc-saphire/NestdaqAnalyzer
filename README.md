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
| Channels/&lt;module&gt; | hit pattern, rate, ToT and time within the heartbeat frame for every channel; hot channels and channels that went silent. For the HR-TDC firmware without ToT (leading words with a ToT field of 0, separate trailing words) the ToT is the time from a leading word to the next trailing word of the channel, when the two are within 500 ns (also across the end of a heartbeat frame or of a time frame, if the frame numbers are consecutive); `pair_dt` shows the signed trailing - leading difference (a trailing word before its leading word gives a negative value) and `edge_kinds` counts the pairs and the words without a partner |
| E88/&lt;detector&gt; | (E88 only) one folder per plane, named as in the detector definition: SC1, SC2, MRPC, AC/SUM, AC/SUM_QTC, AC/AC1_CH, AC/AC2_CH, REFC/layer0, REFC/layer1, TRIG. Hit pattern (segment x side, down in the lower row), and for each side (`_up` and `_down` for two-ended planes, side 0 = up and 1 = down in the channel map) the hits before any coincidence, the ToT and the time relative to the nearest accepted SC pair mean time, binned by segment and labelled with the channel names of the channel map; two-ended coincidences and t(up) - t(down) |
| E88/Trigger | (E88 only) T1 and B2TT record counts and rates, event id steps (B2TT record time - T1 and T1 - SC mean time are in DAQ/analysis) |
| DAQ/analysis | (E88 only) diagnostics conditional on the shared SC selection described below: accepted SC pairs and MRPC pairs per time frame, the fraction of time frames that an SC and MRPC coincidence keeps (by window and over time), the rates of SC-OR, MRPC-OR and T1, the fraction of time frames with a T1, and the excess of the MRPC - SC pair time difference in a signal window over its sidebands (per second and as a running significance); also the distributions themselves: the mean time of an MRPC up/down pair minus that of an SC up/down pair (`mrpc_minus_sc_pair`, range `window.SC_MRPC`, default -200 to 200 ns), the time frames with an SC pair and an MRPC pair and with a coincidence inside `e88sw_mrpc` (`counts`, the selection of the SC and MRPC coincidence filter), T1 - SC mean time (`t1_minus_sc_meantime`) and B2TT record time - T1 (`b2tt_minus_t1`, range `b2tt_search`), and, to check the acceptance pattern of the matrix trigger, the SC counter against the MRPC strip for the pairs in the signal window (`sc_mrpc_correlation`), in the sidebands scaled to it (`sc_mrpc_correlation_sideband`) and their difference (`sc_mrpc_correlation_excess`, and without the MRPC strips whose count is more than `analysis_noisy_factor` (default 3) times the median over the strips: `sc_mrpc_correlation_quiet`, `sc_mrpc_correlation_excess_quiet`, the left-out strips are in the title; the SC axis runs over SC1 then SC2, the MRPC axis is plate * 8 + strip) |
| E88/SC pair TF | (E88 only) time frames with at least one accepted SC pair and their fraction per second |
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
warnings). When present, the synthetic `conformance/matching-v2/index.txt` is also checked: offline-only matching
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

A FileSink that switches files in the middle of a time frame leaves the end of that time frame at the start of the
next file and the beginning of it, cut short by the trailer, at the end of the previous file. nda-replay skips data
that is not a time frame up to the next time frame and drops a time frame that the trailer cuts short; it prints
both and writes them to the JSON summary (`skipped_bytes`, `skipped_regions`, `truncated_frames`, `truncated_bytes`).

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

### Black TOF statistics

When a displayed histogram or canvas contains a black TOF histogram named `chNN`,
the browser shows its statistics in a separate panel beside the drawing. This
applies to the `leading_minus_sc1_pair`, `leading_minus_sc2_pair` and
`leading_minus_mrpc0_pair` through `leading_minus_mrpc2_pair` distributions,
including their shared summary canvases under `DAQ/analysis`. Each black source
histogram in a visible canvas has its own row. ToT and `t1_minus_leading` are not included.
Red `chNN_t1` histograms are not read or used for statistics or fitting. Their existing
overlays and browser Reset behavior are retained. A view containing only a red histogram
has no statistics panel or fit request.

Mean and population standard deviation update with the histogram refresh. They
use the full regular-bin distribution, excluding underflow and overflow, rather
than restricting the moments to the fit interval. The browser uses the ROOT fill
sums when they agree with the regular-bin counts; otherwise it uses the bin centers.
These moments include background and can differ from the fitted peak mean and sigma.

A module Web Worker fits a Gaussian plus a constant background in the fixed
-15 to 0 ns interval when the black histogram is first displayed, then at most once
every 30 seconds while visible and receiving new data. The fit interval is not
selected automatically from the peak. Bins whose centers lie in -15 to 0 ns enter
the fit with their full counts and bin integrals; axis zoom does not change this interval.
The panel shows the Gaussian mean, sigma, fixed fit range and data timestamp. Empty
or low-statistics fit intervals, unresolved peaks, incompatible shapes and unsuccessful
fits show a status instead of Gaussian values.
The worker does not run in the DAQ processing loop and does not draw fit text on the plot.

The browser caches fits by source histogram, so opening an analysis summary and
its original channel view shares the same fit. Browser Reset discards this cache
and both moments and fits then use the same baseline-subtracted counts and fill
sums as the displayed black histogram. Undo browser reset, program Reset and a new
run also discard old fits. A newly opened or reloaded page starts a new browser
cache and displays cumulative data. These statistics do not change histogram
contents, saved ROOT files or the analysis selection.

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

### Multi-word records

Some boards put records of several 64-bit words into their stream: a header word with its own 6-bit type and a
word count in bits 49:44, followed by payload words whose upper bits are arbitrary. Give their type with
`--record-type <type>` so that the payload is not read as TDC or delimiter words (the E88 monitor registers the
type of its B2TT records itself).

### E88 monitor

All analyses that use an SC reference share one chronological SC selection.
SC and MRPC pairs retain their existing definitions: the two ends must belong to
the same counter and differ by no more than `sc_pair_window` or
`mrpc_pair_window`, respectively, normally 50 ns. The pair time is the mean of
the two leading times. SC1 and SC2 are not paired with each other.

SC candidates are inspected in absolute time order, with equal times ordered by
SC module, layer and segment. A candidate is eligible when at least one MRPC pair
satisfies `-10 <= MRPC pair mean time - SC pair mean time < 50` ns. It is accepted
only when at least 30 ns have elapsed since the last accepted SC. A rejected
candidate does not advance that last accepted time. SC1 and SC2 share this
selection and dead time across all counters, rather than selecting independently
for each T1 or histogram. T1 is not required for SC acceptance. The TOF window and
30 ns dead time are fixed analysis cuts.

Accepted SC pairs supply all SC-reference timing plots,
the ordinary and tight T1 matrices, the matrix without T1, the SC pair time-frame
counts, and the SC-dependent distributions, fractions and sideband diagnostics in
`DAQ/analysis`. Each of these analyses then applies its own documented conditions.
Raw channel hits, channel ToT, raw two-ended pair counts and pair time differences,
T1 counts, and timing plots using only T1 remain independent of this selection.
The SC-reference results are conditional on the MRPC-assisted SC selection;
they are not unbiased measurements of MRPC efficiency or accidental background.

The selection joins consecutive complete frames with aligned SC and MRPC board
coverage. An unresolved SC near the frame end can wait for the next frame to
cover its positive 50 ns MRPC search range, so SC-dependent histograms may update
later than raw counts. The last accepted SC time survives valid frame boundaries.
Gaps, Reset and new runs clear this state. Pending candidates at a gap or end of
run are evaluated with the available data. This selection does not change whether
an individual histogram joins its hit and reference across time frames.

For each mapped MRPC channel, the E88 module books two one dimensional TOF distributions below `Channels/<IP>`:

| Folder | Quantity |
|---|---|
| `leading_minus_sc1_pair/chNN` | MRPC channel leading time minus SC1 pair mean time |
| `leading_minus_sc2_pair/chNN` | MRPC channel leading time minus SC2 pair mean time |

The `leading_minus_sc1_pair` and `leading_minus_sc2_pair` folders also contain overview canvases named
`MRPC0_U`, `MRPC0_D`, `MRPC1_U`, `MRPC1_D`, `MRPC2_U` and `MRPC2_D`, for the groups mapped to that IP.
Each canvas has four columns and two rows, with strip 0 through 7 from left to right across the top row,
then the bottom row. The E88 MRPC plane is module 0, layer 0: segments 0 through 7 belong to MRPC0,
8 through 15 to MRPC1 and 16 through 23 to MRPC2; side 0 is U and side 1 is D. An unmapped strip at that
IP leaves an empty pad. With the current mapping, MRPC0 and MRPC1 are below 192.168.10.30 and MRPC2 is
below 192.168.10.31. The canvases reference the individual histograms, update with the monitor, support
both global and browser local resets, and are saved alongside the histograms in the ROOT file.

For MRPC channels, these two folders also contain `chNN_t1` and `chNN_overlay`.
The overlay canvas draws `chNN`, using all accepted SC references, in black and
the T1-selected subset in red. The six MRPC overview canvases draw the same red overlay
on each channel pad. A combination is selected only when the same T1 satisfies
both `matrix_t1_sc` for `T1 - SC pair mean time` and `matrix_t1_mrpc` for
`T1 - MRPC channel leading time`. Each window defaults to `t1_search` when not
specified. Lower limits are included and upper limits are excluded. Selection
uses the individual MRPC hit, without requiring its opposite-side hit or valid
ToT. The SC reference must already have passed the shared MRPC-pair eligibility
condition, which can be satisfied by another MRPC pair. Multiple qualifying
triggers do not duplicate a combination.
All three times must be available in the current input time frame; this overlay
does not join triggers across time frames. Both the black and red distributions
use the same accepted SC references.

The same MRPC overview layout is available in `t1_minus_leading`.
The `t1_minus_leading` folder also contains SC summaries by side.
For non-MRPC planes with more than eight segments, summaries are split into blocks
of eight, named for example `SC1_U_seg00_07`. Pad positions follow segment number,
including blank positions for channels absent from that IP.
In the browser, detector summary canvases appear before individual channel entries in
`leading_minus_sc1_pair`, `leading_minus_sc2_pair` and `t1_minus_leading`, with channel entries
retaining their existing numeric order.

Every mapped detector channel also has a one dimensional reconstructed ToT histogram
at `Channels/<IP>/tot_channels/chNN`, with 240 bins from -10 to 50 ns (0.25 ns per bin). A valid
positive width is filled once per pulse, independently of T1 or SC coincidences;
widths of 50 ns or more enter overflow. This folder contains the same detector and
side summaries, including MRPC0 through MRPC2, SC, AC, REFC and trigger planes.
Individual histograms are listed in channel number order. All summaries share their
individual histogram objects and support live updates, saving and resets.

For SC and MRPC channels, `tot_channels` and `t1_minus_leading` show a red subset over the original
black distribution in both the channel views and detector summaries. The selection uses the same
accepted SC pair, individual MRPC hit and common T1 as the red SC-reference TOF overlays above:
`matrix_t1_sc` applies to `T1 - SC pair mean time`, and `matrix_t1_mrpc` applies to
`T1 - MRPC channel leading time`. The MRPC hit must also be inside the existing SC-reference TOF
range (`window.SC_MRPC`, default `-200 <= MRPC hit time - SC pair mean time < 200` ns).
The MRPC selection marks that individual hit; its own opposite-side hit is not required.
The SC selection marks the exact two end hits that formed the participating accepted SC pair.
All participating hits, the SC pair and T1 must be available in the same input time frame.

| Red distribution | Counting rule |
|---|---|
| MRPC SC-reference TOF | Once per MRPC hit and accepted SC pair, even with several qualifying T1 records |
| Reconstructed ToT | Once per selected physical hit per input time frame, with a positive reconstructed width |
| T1 minus leading time | Once per physical hit and qualifying T1 record, even with several matching SC or MRPC associations |

The existing T1 histogram range still applies. The original black distributions retain their existing
selection and counts; the red ToT selection applies to SC and MRPC channels.

MRPC overview canvases are also grouped below `DAQ/analysis/MRPC`; the existing `Channels/<IP>` views remain available:

```text
DAQ/analysis/MRPC/
|-- t1_minus_leading/
|-- tot_channels/
`-- leading_minus_sc_pair/
    |-- leading_minus_sc1_pair/
    `-- leading_minus_sc2_pair/
```

Each leaf contains `MRPC0_U`, `MRPC0_D`, `MRPC1_U`, `MRPC1_D`, `MRPC2_U` and `MRPC2_D` in the same four by two layout.
These canvases draw the existing channel histogram objects, without additional filling or duplicate counts.
The SC TOF canvases use the same black accepted-SC distributions and red subsets selected by the common T1 conditions above.
Live updates, ROOT-file saving, global Reset and browser local Reset retain their existing behavior.

The existing SC T1 time-difference and reconstructed ToT summaries are grouped below `DAQ/analysis/SC`:

```text
DAQ/analysis/SC/
|-- t1_minus_leading/
`-- tot_channels/
```

Each leaf groups SC1 and SC2 summaries by side and blocks of up to eight segments, following the channel map
and the existing names such as `SC1_U_seg00_07`. The canvas count depends on the mapped sides and segment blocks.
These canvases share the existing channel histogram objects and retain the `Channels/<IP>` views,
selection conditions, counts, live updates, ROOT-file saving and global and browser local Reset behavior.

Reconstructed widths are used by the one dimensional
`Channels/<IP>/tot_channels/chNN` plots.
The existing `E88/<detector>/tot_up`, `tot_down` and single-sided `tot` plots
continue to use the positive encoded `hit.tot` field converted to ns.
The generic `Channels/<IP>/tot` plot also retains its original main behavior,
including its existing fallback for HR-TDC words with zero encoded ToT.

Mapped REFC channels have the same per-channel T1 and SC-reference timing plots
as MRPC channels. The current map places twelve REFC channels on
192.168.10.35. Summary canvases in `t1_minus_leading` and both `leading_minus_scX_pair`
folders use `REFC_layer0_U`, `REFC_layer0_D`,
`REFC_layer1_U` and `REFC_layer1_D`, with segments zero through two in the first three
pads. The existing `tot_channels` spectra and summaries retain their current binning.
REFC T1 ranges share `--t1-mrpc-range` and `--t1-bin-ns`; SC-reference ranges share
`window.SC_MRPC`. REFC does not contribute to MRPC pair or SC-MRPC coincidence counters.
All in-window REFC hit and accepted SC-pair combinations are counted without a REFC opposite-side
coincidence requirement.

For REFC channels, `leading_minus_sc1_pair` and `leading_minus_sc2_pair` also contain `chNN_t1`
and `chNN_overlay`. The overlay draws the original distribution in black and the T1-selected subset
in red. A combination enters the red subset when at least one T1 in the same input time frame satisfies
`matrix_t1_sc[0] <= T1 - SC pair mean time < matrix_t1_sc[1]` for its accepted SC pair.
The window defaults to `t1_search` when `matrix_t1_sc` is not specified.
The REFC hit uses the existing same-frame SC-reference TOF range, `window.SC_MRPC`.
The `matrix_t1_mrpc` cut is not applied to the REFC hit, and REFC opposite-side coincidence or valid ToT
is not required. Each REFC hit and accepted SC pair combination is counted once, regardless of how many
T1 records satisfy the SC timing window. The existing SC and MRPC red selection conditions are unchanged.

The REFC MRPC-reference folders are `Channels/<IP>/leading_minus_mrpc0_pair`,
`Channels/<IP>/leading_minus_mrpc1_pair` and `Channels/<IP>/leading_minus_mrpc2_pair`.
Each folder contains only REFC channels with the matching number: REFC0 with MRPC0,
REFC1 with MRPC1 and REFC2 with MRPC2, for both REFC layers and sides.
For standard REFC module 0, layers 0 and 1, the REFC number is the channel-map segment ID, 0 through 2.
Histograms, counts and summaries include only these matching combinations.
Each quantity is the REFC channel leading time minus the mean time of a matched MRPC strip pair.
References come from MRPC module 0, layer 0: segments 0 through 7 are MRPC0, 8 through 15 are MRPC1,
and 16 through 23 are MRPC2, so the MRPC number is the integer part of `strip segment ID / 8`.
Pairing uses the existing `mrpc_pair_window` and uses each end hit at most once.
Each matched strip pair supplies its own reference time. All REFC hit and MRPC pair combinations with matching numbers,
within the histogram range and the same input time frame, enter the black distribution independently of SC acceptance.
The blue dashed subset uses the same combinations with zero-based MRPC strip 4. Its segment IDs are 4, 12 and 20
for MRPC0, MRPC1 and MRPC2, respectively. The blue histogram is saved as `chNN_strip4`.

A combination enters the red subset when at least one T1 in that input time frame satisfies
`matrix_t1_mrpc[0] <= T1 - MRPC pair mean time < matrix_t1_mrpc[1]`.
The window defaults to `t1_search` when `matrix_t1_mrpc` is not specified.
Each REFC hit and MRPC pair combination is counted once, regardless of the number of qualifying T1 records.
There is no T1 timing gate on the REFC hit and no REFC opposite-side or ToT requirement.
These plots use the same `window.SC_MRPC` axis range and binning as the REFC SC-reference TOF plots.

The same summaries for both REFC layers are also grouped below `DAQ/analysis/REFC`:

```text
DAQ/analysis/REFC/
|-- t1_minus_leading/
|-- tot_channels/
|-- leading_minus_sc_pair/
|   |-- leading_minus_sc1_pair/
|   `-- leading_minus_sc2_pair/
|-- leading_minus_mrpc_pair/
|   |-- leading_minus_mrpc0_pair/
|   |-- leading_minus_mrpc1_pair/
|   `-- leading_minus_mrpc2_pair/
`-- mrpc_strip_multiplicity/
```

The SC-reference, ToT and T1 timing leaves retain the `REFC_layer0_U`, `REFC_layer0_D`,
`REFC_layer1_U` and `REFC_layer1_D` summaries for all mapped REFC channels, with eight pads per canvas
and the three REFC segments in the first three pads.
Each MRPC-reference leaf instead has one canvas named `REFC0`, `REFC1` or `REFC2`, matching its reference.
The `mrpc_strip_multiplicity` group has the same three summaries, with channel histograms under
`Channels/<IP>/mrpc_strip_multiplicity/chNN`. For each REFC leading hit the histogram records the number of
MRPC pairs on each strip of the corresponding plate in the same time frame and black TOF window.
The horizontal axis is the local strip ID from 0 to 7. The vertical axis includes zero for strips without
a coincidence and puts multiplicities above 16 in overflow. The color scale counts REFC hits.
Its two by two layout shows layer 0 U, layer 0 D, layer 1 U and layer 1 D in pads 1 through 4,
respectively, using only the four channels of that REFC number.
All summaries share the channel histogram objects, binning, selection and counts. The `Channels/<IP>`
views, live updates, ROOT-file saving and global and browser local Reset behavior remain available.
All reference leaves draw the same overlays as their channel views, including the additional blue subset
in the MRPC0, MRPC1 and MRPC2 leaves.
The REFC `tot_channels` and `t1_minus_leading` views retain their original black distributions.

AC SUM, SUM QTC, AC1 and AC2 channels use the same per-channel timing folders. The current map puts all 48 AC channels on 192.168.10.34. Summary groups are
`AC_SUM_seg00_07`, `AC_SUM_seg08_15`, `AC_SUM_QTC_seg00_07`, `AC_SUM_QTC_seg08_15`,
`AC_AC1_CH` and `AC_AC2_CH`. Pads follow segment order, including channels whose
hardware numbers wrap at the end of a group. AC T1 ranges share `--t1-mrpc-range`
and `--t1-bin-ns`. AC SC-reference ranges use the existing detector time-window
settings: `window.AC` with per-plane overrides such as `window.AC_SUM_QTC`.
The current parameters specify -100 to 100 ns for AC and -100 to 300 ns for SUM QTC.
Every in-window AC hit and accepted SC-pair combination is filled. Throttling vetoes suppress
reconstructed `tot_channels` entries while keeping leading-time entries.
AC hits do not count as MRPC coincidences. The new `tot_channels` spectra use
-10 to 50 ns in 0.25 ns bins.

SC1 is detector SC, module 0, layer 0; SC2 is detector SC, module 1, layer 0.
Each pair that passes the shared chronological SC selection is a separate
reference. Every MRPC leading hit is combined with all accepted references of
the selected SC detector in the same input time frame whose difference is in the
histogram range, including the lower bound and excluding the upper bound.
The black distributions do not additionally require T1 or an opposite-side match
for that individual MRPC hit. Entries count hit-reference combinations, which
can still include accidental combinations after the common SC selection.
These distributions do not join hits and references across input time frames;
heartbeat offsets within a time frame are included.

The time range and binning match `DAQ/analysis/mrpc_minus_sc_pair`: `window.SC_MRPC` in the settings file,
default -200 to 200 ns with 400 bins. SC1 and SC2 references are kept separate, and channels are listed in
ascending channel number order. Hits without a valid ToT still enter these one dimensional plots.
The time differences are uncorrected; no time walk correction is applied.

`DAQ/analysis/t1_sc_mrpc_cluster` is a separate matrix of two-ended SC and MRPC
pairs associated with each T1.
The X axis has 22 clusters shared by SC1 and SC2: segment IDs 0 and 1 from either
detector share cluster 0, IDs 2 and 3 share cluster 1, through ID 42 alone in
cluster 21. The cluster index is the integer part of `segment ID / 2`, with no
SC1 or SC2 offset. The Y axis has 12 clusters, four each for MRPC0,
MRPC1 and MRPC2, with adjacent strips paired in increasing order. A cluster is
active when either constituent segment in either SC detector has an accepted
SC pair, or either constituent MRPC strip has a valid two-ended pair. Pairing and time cuts are applied to each detector hit before
grouping. SC1 and SC2 times are not averaged, and their ends are not paired across
detectors. Hits from both detectors in the same cluster share the existing
deduplication rule. The older `sc_mrpc_correlation` plots retain their separate
SC1 and SC2 counter axes.

The existing `sc_pair_window` and `mrpc_pair_window` define the two-ended pairs.
Settings `matrix_t1_sc` and `matrix_t1_mrpc` each take two limits in ns for
`T1 - pair mean time`, with the lower limit included and the upper limit excluded.
Each defaults to `t1_search`, normally `0 400`. These are association windows,
not a calibrated identification of which hardware input caused the trigger.
For each accepted SC pair, the same MRPC pair must satisfy its T1 window and
`-10 <= MRPC pair mean time - SC pair mean time < 50` ns with that SC pair.
SC and MRPC clusters are therefore filled from qualifying pair combinations,
not from all combinations of independently active clusters. There is no ToT cut,
noisy-strip removal or acceptance mask on this matrix. Each qualifying cluster
combination is counted once per T1, even when several hits or both constituent
segments contribute. One T1 can fill several distinct cells, so the matrix
integral need not equal the T1 count.

The matrix reuses the existing two-ended pairs, which are formed within one time
frame. Association of those pairs with T1 also spans consecutive time frames
when the mapped detector and T1 boards have aligned complete heartbeat coverage.
Only the required time-window tails are retained. Gaps prevent cross-frame
association; pending triggers are finalized with the available pairs at a gap or
end of run. Reset and a new run discard pending associations. SC acceptance is
shared with the other SC-reference analyses and is never restarted for each T1.

`DAQ/analysis/t1_sc_mrpc_cluster_tight` provides a separate 22 by 12 matrix
with the following fixed cuts in ns:

- `220 <= T1 - SC pair mean time < 260`.
- `-10 <= T1 - MRPC leading time < 700` for both ends of a matched MRPC pair.
- `-10 <= MRPC pair mean time - SC pair mean time < 50`.

The same T1 and the same accepted SC pair are used for all three conditions. Both MRPC
leading edges must pass the T1 window individually. The MRPC to SC time difference
uses the mean of the two MRPC leading times. The existing SC and
MRPC two-ended coincidence definitions are retained, with no ToT requirement.
Each cluster combination is counted once per T1. These fixed cuts are independent
of `matrix_t1_sc` and `matrix_t1_mrpc`, which continue to control the original
matrix. With the default 50 ns MRPC pair window, these cuts imply
`145 < T1 - MRPC leading < 295` ns, so the wider MRPC-T1 cut is explicitly
checked but does not reject additional pairs with the default pairing window.

The tight matrix carries only the required SC and MRPC tails across consecutive
complete aligned detector and trigger frames. All eligible detector times precede
the T1, so each T1 is finalized when its frame is processed. Gaps, Reset and new
runs clear the carry state. The underlying two-ended pairs are still formed
within a time frame. The shared SC selection is applied before these tight cuts.

`DAQ/analysis/sc_mrpc_cluster_100ns` uses the same 22 by 12 cluster axes without
requiring T1. It reuses the accepted SC pairs and two-ended MRPC pairs and requires
`-50 <= t(MRPC pair) - t(SC pair) < 50` ns, a total width of
100 ns. Each candidate pair is checked individually before any cluster grouping.
The first valid combination opens a counting interval at its SC mean time.
Accepted SC pairs in the next 100 ns share that interval, with its upper boundary
excluded. This 100 ns cell-counting interval is separate from the shared 30 ns SC
acceptance dead time.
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
cluster TH2 histograms. Boundary lines are attached to each histogram's ROOT function list.
The file is read once at startup and its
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

For `tools/analyzer-dev.py run`, pass `--matrix2d-file FILE` after its `--`
separator. The FairMQ monitor accepts the same option. Direct file replay can use:

```bash
build/bin/nda-replay --input <run file> --param <parameter index> \
  --matrix2d-file <HUL matrix file> --http http:<port>
```

The E88 module also books `Channels/<IP>/t1_minus_leading/chNN` for every mapped SC, MRPC, REFC and AC channel.
These are one dimensional distributions of T1 leading time minus the individual channel leading time in ns.
Every combination in the configured range is counted once, including hits without ToT and hits without an
opposite side coincidence. Positive values mean the detector hit arrived before T1. Counts are combinations,
not events. The channel named `T1` in the channel map supplies the reference; a missing T1 mapping produces a warning.

Channels are listed in ascending channel number order. The T1 time axes use the options below.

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

For the black T1 distributions, times include heartbeat frame offsets. Combinations can cross a time frame boundary when the T1 board and
the detector board cover the same consecutive heartbeat range on both sides of that boundary. Only the final
window of copied timestamps is retained. Sampling gaps, malformed inputs, missing or nonconsecutive heartbeat
coverage, incomplete or timed out frames, run changes and global resets break that history. Combinations of
available hits within the current time frame are still counted. Data dropped before reception cannot be recovered.
Missing or mismatched board coverage therefore makes boundary counts incomplete. No buffer is retained after a run.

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
  `matching_profile` and `matching_run` are known offline-only kinds: their payloads are not opened,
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
`t1_window` and `e88sw_dead` are known keys that the monitor does not use; the
shared SC acceptance has a fixed 30 ns dead time. `e88sw_mrpc` controls the
conditional coincidence diagnostics and does not change the fixed shared SC
eligibility window of -10 to 50 ns. The channel named `T1` is the E88 trigger.
Two-ended detector pairs are formed within one input time frame. Shared SC
selection and the cluster matrices can associate pairs across consecutive complete
aligned frames, while per-channel SC-reference histograms remain frame-local.
T1 and B2TT records are matched across time frames.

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
