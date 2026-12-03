# TDC edge and ToT storage

The DAQ file stores 64-bit TDC words inside heartbeat frames. The word type is in
bits 63 through 58: 0x0B is the protocol leading edge and 0x0D is the protocol
trailing edge. These type names do not change with discriminator polarity.

For HR-TDC, both edge words carry the channel in bits 57 through 51 and the timestamp
in bits 28 through 0. The original encoded ToT field is bits 50 through 29 of the
0x0B word. Time and ToT fields use units of 1/1024 ns.

For LR-TDC, the current v1 layout uses channel bits 57 through 50, timestamp bits
33 through 15, and encoded ToT bits 49 through 34, in units of 1 ns.

The raw decoder is `core/format/TdcWord.hh`, based on
`external/nestdaq-user-impl/AmQStrTdcData.h`. It preserves the raw field meanings.
`core/format/PulseWidth.hh` separately reconstructs intervals as
`t(next 0x0D) - t(0x0B)` on the same FEM and channel within one heartbeat frame.

In the output ROOT file, `Channels/<IP>/raw_tot` shows the original nonzero encoded
ToT field, while `Channels/<IP>/tot`, detector ToT plots and ToT correlations show
the reconstructed width. `edge_kinds` counts both raw edge types, and `time_in_frame`
shows raw 0x0B timestamps. Individual raw edge words remain in the DAQ file and are
not written as an event tree in the histogram ROOT file.

All detector and T1 timing retains the original 0x0B leading time. SC references
use the mean of the two SC 0x0B timestamps. Each reconstructed ToT is associated
with its starting 0x0B hit in timing correlations. The software pairing convention
does not by itself establish the physical polarity at the TDC input.
