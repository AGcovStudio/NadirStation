# Plugin architecture

The application is a host: it owns the receiver loop, the ingress queue, the decode thread and the
windows. Everything that can be replaced lives in a plugin loaded at run time.

```
sdk/include/nadir/sdk/     the contract (IPipeline, IReceiver, IDspStage, IHost, payloads)
core/                      nadir_core: PluginRegistry, ReceiverBridge, I18n, IqFile
dsp/                       nadir_dsp: the DSP primitives (Qt-free)
plugins/sdr/               one module per input, each with its driver in drivers/
plugins/dsp/               the default DSP module: stages/ by family, one table entry per stage
plugins/pipelines/         one module per downlink that needs its own code
plugins/outputs/           where a chain ends: files, text, IQ recordings, xRIT images
pipelines/                 chains that are just wiring, as JSON
app/                       the application itself
  mainwindow*.cpp          the frame, menus and page switching
  ui/                      one file per page and the shared widgets
  decoder/                 the host: ingress queue, threads, IHost, selection
  payload/                 link layers (CCSDS, Viterbi, xRIT, GVAR, LRPT, HRPT)
  products/                calibration, projections, colour maps, image products
  support/                 orbit prediction, logging, globe, space weather
scripts/                   build, installer and release scripts (run from anywhere)
lang/                      interface text (see docs/LANGUAGES.md)
tests/                     what can be decided without a device or a recording
```

The application's folders are also include paths, so a file says `#include "gk2adecoder.h"` and
never has to know which folder it lives in; moving a file between subsystems does not rewrite every
include that mentions it. The dependency direction is one-way: `app` uses `core` and `sdk`, a plugin
uses `sdk` (`core` for the registry and the text lookup), and nothing in `core`, `sdk` or `dsp` knows
that a window exists.

## Why Qt plugins

Every plugin is a `QObject` with `Q_PLUGIN_METADATA`; the host finds it with `QPluginLoader` and
casts it to the interface. That keeps the existing `QObject`/signal style, needs no hand-written
`LoadLibrary`, and gives a clean failure path: a plugin built for another SDK is refused by an ABI
number rather than crashing through a shifted vtable.

The price is that a plugin must be built with the same compiler and Qt version as the host. For an
application distributed as one package that is already true; `scripts/build_windows.bat` and
`scripts/build_linux.sh` build host and plugins together.

Objects are created and destroyed through the plugin (`createReceiver`/`destroyReceiver`), not with
`delete` across the boundary, so a plugin built with a static runtime still frees its own memory.

## Two levels: stages and pipelines

A **stage** is one step of signal processing: a filter, a carrier loop, a timing loop, an
interleaver, a convolutional or BCJR decoder. A **pipeline** is a chain of stages for one downlink.

```
bits -> conv encoder -> interleave -> map -> [ channel ] -> fir -> agc -> timing -> costas -> slicer
```

When the chain is a plain sequence of known stages, it is **data**: a JSON file names the stages in
order, with their parameters (`pipelines/*.json`). When the downlink needs bookkeeping of its own —
frame sync behind a scrambler, calibration, product assembly, a rescue decoder — it is a **plugin**,
because writing that as "just wiring" would produce a worse copy of the same code.

| Interface | One per | The host calls |
|---|---|---|
| `IReceiver` | input device | `open`, `start`, `stop`, `setGainLive`, callbacks |
| `IDspStage` | one processing step or output | `configure(json)`, `process(Buffer in, Buffer out)`, `finish`, `metrics` |
| `IPipeline` | a downlink (DLL or JSON) | `matches`, `configure(host, config)`, `start`, `process`, `flush`, `stop` |
| `IHost` | the application | implemented by `NadirStationDecoder`; the only way out of a plugin |

## The interface and the chain

The window and the receive chain meet in one place, and it is deliberately small.

```
plugin registry ──► Input list ──► ReceiverOptions ──► ReceiverBridge ──► IReceiver (plugin)
                        │                  │                  │
                        │                  │                  └─ samples ─► ingress queue ─► decoder
                        │                  └─ fields() → rows, stored under receiver/<id>/<key>
                        └─ receivers() → entries, sorted by ReceiverInfo::order

decoder ──► NadirStationDecoder signals ──► pages (spectrum, constellation, preview, event log)
        └─► IPipeline (plugin or JSON) ──► products on disk
```

| From | To | How |
|---|---|---|
| plugin | Input list | `IReceiverPlugin::receivers()`: id, display name, `ReceiverCaps`, order |
| plugin | panel rows | `fields()`: type, label, range, default; the host draws, stores and returns them in `ReceiverRequest::extras` |
| panel | device | `ReceiverBridge`: one object, rebuilt only when the selection changes while idle |
| device | decoder | samples callback → the ingress queue, then the decoder thread |
| decoder | pages | signals; pages never call into the decoder except to configure it |
| satellite | pipeline | `SessionConfig` from the selection; the plugin's `matches()` decides |

Three properties follow from that and are worth keeping:

**The host does not name a device.** `caps` (gain? network? file? highest rate? native format?)
decides which controls are enabled, which checks run before `start()`, and how Auto records. A new
SDR inherits all of it from what it declares — see `docs/PLUGINS.md` for the worked example.

**The host does not own the device's bus.** `IReceiver` is opened in `start()` and destroyed in
`stop()`; drivers manage their own threads and report through callbacks. The decoder's only
assumption is that samples arrive in order and that the rate is known before the first block (which
is why a file input reports its rate through `sampleRateChanged`, blocking, before playback).

**A page subscribes; it is not called.** The four pages that show live state (processing, decoder,
system, GGAK) subscribe to the decoder's signals and to one display mailbox for spectrum and
constellation. Nothing repaints from a driver thread, and a slow page cannot slow the receiver: the
mailbox keeps only the newest frame.

What is deliberately *not* general: the satellite table (frequency, symbol rate, demodulator
defaults) is still in the application. It describes the services this station was built for, it is
reference data rather than a device, and moving it into plugins would mean a plugin per service
before a second receiver for that service exists.

`Buffer` carries one of four kinds between stages: `Iq` (complex samples), `Soft` (soft symbols or
LLRs), `Bits` (one bit per byte) or `Bytes`. Each stage declares what it accepts and produces, and
the chain runner checks the declared kinds before the first sample, so a mis-wired file names the
stage that does not fit instead of failing silently later.

A stage declares a **role**: `Processing` hands data on, `Output` writes it and produces nothing.
An output is only the last stage of a chain, which is why a chain in JSON can end in "write the bits
to a file" without the chain runner knowing what a file is — and why a future node editor can offer
outputs as the sink of a wire without guessing from payload types.

A pipeline reports page payloads with `IHost::event(topic, QVariant)` — `topic::kGgakStatus`,
`kDiagnostics`, and so on. Adding a page means adding a topic and a payload type, never a virtual
function.

## The default DSP module

`plugins/dsp` is the "big DSP DLL": every stage a chain is built from, addressed by id. The stages
are one file per part of a chain -- `stages/Filters.cpp`, `Timing.cpp`, `Carrier.cpp`, `Mapping.cpp`,
`Fec.cpp`, `Framing.cpp`, `Demod.cpp` -- and `DspPlugin.cpp` only concatenates their registration
tables. A new
stage is a class and one `push_back` in the file it belongs to.

| Stage | What it is |
|---|---|
| `fir.rrc` | root-raised cosine matched filter, tap spacing from the sample and symbol rates |
| `fir.integrate` | integrate and dump: rectangular matched filter, one sample per symbol |
| `fir.dcblock` | one-pole high-pass, removes the tuner's own DC spike |
| `manchester.mf` | half-symbol +1/−1 correlation, for PM/Manchester links |
| `agc.power` | power normalisation |
| `mixer.nco` | fixed frequency shift, for a known tuning offset |
| `timing.mm` | Mueller & Muller symbol clock, from the decisions |
| `timing.gardner` | Gardner clock on two samples per symbol, tolerant of a carrier offset |
| `costas.bpsk`, `costas.qpsk` | decision-directed carrier loops, second order |
| `slicer.soft`, `slicer.bits` | symbols to soft values or hard bits |
| `map.bpsk`, `map.qpsk` | transmitters, for loopback tests |
| `diff.decode.soft`, `diff.decode.bits` | differential detection (z·conj(z−1)) and NRZ-M / NRZ-S |
| `sync.marker` | drops bits until a known marker, then passes the frame |
| `demod.psk`, `demod.qpsk` | the measured composite demodulators, kept whole |
| `fec.viterbi.r12`, `fec.bcjr.k7` | the CCSDS rate-1/2 K=7 decoders |
| `fec.randomize` | CCSDS additive randomiser; scrambles and descrambles alike |
| `fec.rs.255.223` | the interleaved CCSDS Reed-Solomon code, the one the live receiver corrects with |
| `conv.k7.enc`, `interleave.block`, `deinterleave.block` | transmitter side of the coding chain |
| `bits.pack`, `bits.unpack` | octets and bits, either bit order; a partial byte is carried across blocks |
| `frames.cadu` | scans for the CCSDS marker wherever it falls and emits whole frames from it |
| `crc.verify` | CRC-16/CCITT or CRC-32/MPEG-2 trailer, drops the frames that fail |
| `fir.decimate` | windowed-sinc low-pass plus integer decimation, so any input rate fits a fixed chain |

The last four are where a chain stops being a signal. They exist as four stages and not one "decoder"
because a chain that needs only two of them should not pay for the third, and because each one has a
property worth testing on its own: `bits.pack` carries a partial byte into the next block instead of
padding it (padding would shift every frame after the first block boundary by one bit), `frames.cadu`
emits a frame only from its marker and only when it is whole, `crc.verify` decides what reaches a
file, and `fir.decimate` filters before it throws samples away.

Timing, carrier, mapping and FEC are checked one at a time in `tests/stages.cpp`, and the four
framing stages in `tests/framing.cpp`: the Gardner loop
has to recover a clock from a shaped signal delayed by 1.3 samples, the QPSK loop has to remove a 40
degree offset, the randomiser has to be its own inverse, and Reed-Solomon has to repair a corrupted
CADU. Each check asserts the property the stage exists for, not a golden sample.

`demod.psk` and `demod.qpsk` stay whole on purpose: their carrier and timing loops share state, and
splitting one object into two stages that each own half a loop would be a worse design than the one
already measured against the recordings.

The same reasoning applies one level below the stage ids. `app/payload/dvbs2.h` holds the DVB-S2
physical layer the FY-4B HRIT-II receiver demodulates with -- the PLHEADER and its PLS code, the
payload scrambling sequences, the BB layer header and the rate-8/9 LDPC decoder -- in one file
instead of inside the receiver that needed it first. It is deliberately not a stage: the frame clock,
the carrier estimate and the transport stream that make those primitives useful are the receiver's,
and a stage that owned half of that state would fail for the reason above. What is shared is the
standard; what stays with the spacecraft is everything that depends on which spacecraft it is.

A separate plugin may register the same id; the registry takes the last one, so a new decoder can be
tried without rebuilding this module.

## Outputs

`plugins/outputs` is where a chain ends. Each module is a stage plugin like any other, and each stage
declares `StageRole::Output`, `produces = None` and `sink = true`; the JSON validator refuses an
output that is not a sink.

| Module | Stages | What it writes |
|---|---|---|
| `out_files` | `output.file`, `output.bits`, `output.text`, `output.jsonl`, `output.null` | raw bytes, packed bits, text products with one header, one JSON object per block, or nothing |
| `out_iq` | `output.iq.wav`, `output.iq.cs16` | the IQ stream, as a WAV whose header is patched at the end, or raw interleaved |
| `out_xrit` | `output.xrit.file`, `output.xrit.image` | whole xRIT files split on their own headers, or image data fields expanded to PNG |

Everything an output can be told lives in its params: `dir` (a subfolder of the session), `name`,
`extension`, `append`, `digits`, plus the stage's own keys (`bitOrder`, `header`, `hexLimit`,
`keepRaw`, `sampleRate`). Files land under the session directory the host creates, never at a path
the stage invents.

`output.xrit.image` parses the CGMS header with `parseXrit()` and expands the data field with
`decompressImage()`, both from `nadir_elektro` — the same code the ELEKTRO-L pipeline uses, so a file
written here decodes exactly like one written there. It does not calibrate: it maps the native bit
depth to 8 bits and hands the PNG to the Images page. Calibrated products belong to the pipeline
that knows the instrument.

## Adding a JSON chain

```json
{
  "id": "lrit-bpsk",
  "name": "LRIT BPSK chain",
  "match": { "satellite": "GK-2A", "symbolRate": 128000 },
  "stages": [
    { "id": "fir.rrc", "params": { "alpha": 0.5, "span": 8, "symbolRate": 128000, "sampleRate": 512000 } },
    { "id": "agc.power", "params": {} },
    { "id": "timing.mm", "params": { "samplesPerSymbol": 4 } },
    { "id": "costas.bpsk", "params": { "loopBandwidth": 0.02 } },
    { "id": "fec.viterbi.r12", "params": {} }
  ]
}
```

Drop the file in `pipelines/`; it is copied beside the executable and offered to the decoder when a
satellite is chosen. `match` decides when it applies — omit both keys and the chain is never
selected automatically, which is what the bench and recorder chains do.

A chain may end in an output:

```json
{ "id": "lrit-frontend", "name": "LRIT front end",
  "stages": [
    { "id": "fir.rrc", "params": { "alpha": 0.5, "span": 8 } },
    { "id": "slicer.soft", "params": {} },
    { "id": "fec.viterbi.r12", "params": {} },
    { "id": "output.bits", "params": { "dir": "bits", "name": "lrit" } }
  ] }
```

Every stage also receives the session facts it may need — `sampleRate`, `symbolRate`, `satellite`,
`sessionSampleRate` — filled in from the reception when the file does not state them, so a chain does
not have to repeat what the receiver already knows and cannot disagree with it.

`--pipeline <id>` runs a chain by id whatever the match rules say:

```sh
NadirStation --pipeline iq-recorder      # record the selected downlink as WAV
NadirStation --pipeline lrit-frontend    # demodulate and dump the bits
```

That is what makes the shipped chains real rather than examples: the recorder chain is the plainest
way to keep a pass, and the front-end chain is a way to look at the link before the framer. A chain
that matches nothing can still be chosen; a chain that matches a satellite is still only a fallback
for a downlink no plugin claims.

## Adding a pipeline

The GGAK chain (`plugins/pipelines/pipe_ggak.cpp`) is the worked example.

1. Copy the satellite's glue out of `NadirStationDecoder` (`processXxxSamples`, `publishXxx`,
   `finalizeXxx`) into a class implementing `IPipeline`.
2. Replace the member state it used with members of that class. The demodulators, deframers and
   product writers stay as they are; only `outputRoot_`, `log::write`, `emit ...` and
   `archiveFrame(...)` change, into `host_->outputRoot()`, `host_->status(...)`,
   `host_->event(...)` and `host_->archiveFrame(...)`.
3. `matches()` returns true for the downlink this chain takes: symbol rate, and the name where two
   services share a rate.
4. Add the target in `plugins/pipelines/CMakeLists.txt` with the decoder sources it needs.
5. Delete the corresponding chain from `NadirStationDecoder`. Until it is deleted the plugin wins —
   `selectPipeline()` runs before the built-in if-chain — so a port can be reviewed before the old
   code is removed.

A pipeline can be replaced without touching the application: the registry takes the last plugin that
claims an id, so a development build of one chain shadows the shipped one.

## Porting status

| Chain | Where it lives now |
|---|---|
| ELEKTRO-L GGAK | `pipe_ggak` (plugin) |
| FY-4B / FY-4C HRIT | `pipe_fy4` (plugin) |
| GOES GVAR | `pipe_gvar` (plugin) |
| GOES SD | `pipe_goes_sd` (plugin) |
| ELEKTRO-L LRIT / HRIT | `pipe_elektro` (plugin) |
| GK-2A HRIT | `pipe_gk2a_hrit` (plugin) |
| MetOp AHRPT / METEOR HRPT | `pipe_polar` (plugin) |
| METEOR LRPT | `pipe_meteor_lrpt` (plugin) |
| FY-2G/H S-VISSR | `pipe_fy2` (plugin), over `app/payload/svissr/SvissrReceiver` |
| GK-2A LRIT | `pipe_gk2a_lrit` (plugin), over `app/payload/gk2alink` |

The S-VISSR link layer is now its own module. `app/payload/svissr/SvissrLink.{h,cpp}` holds the
15-bit scrambler, the symbol correlation that starts it, the marker search in the generator's own
register and the frame cutter -- everything between demodulated bits and whole frames, and nothing
else. The decoder keeps the part that needs the application: line parsing, sector decoding, the
picture cycle, calibration and the manifest writer. That split is the prerequisite for the plugin,
not the plugin itself: a pipeline can now own the link without owning a window, and the locker can
be fed synthetic bits in a test.

The picture itself is now a service as well. `app/products/PictureCycle.{h,cpp}` takes a request
(the lines of an observation, where to write, the calibration block) and returns what it wrote: the
quicklook, the full-disk test, the calibration lookup table, the 8-bit PNGs and the session manifest.
It owns no decoder state and holds no window, so FY-2 and GK-2A LRIT cannot drift apart in the way
one of them names a folder, rounds a calibration value or decides that a disk is complete.

The last two chains are ported, and the shape is the same for both: the work between the demodulator
and the products is one unit, and the plugin is a modem plus a session in front of it.

- `app/payload/gk2alink.{h,cpp}` -- `gk2a::LritLink`: the concatenated Viterbi/ASM/Reed-Solomon
  decoder, the CADU-to-file reassembly, the product service (`Gk2aLritCycle`) and the
  re-acquisition policy. Its `feed()` returns what the caller should show and, when the link is
  dead, which carrier offset to seed the demodulator with; the demodulator itself stays with the
  caller, because on a retune the application resets its constellation and its HRIT chain together.
- `app/payload/svissr/SvissrReceiver.{h,cpp}` -- `svissr::Receiver`: the twelve-sector parse with
  its CRC correction, the BCD line counter and DOC continuity rules, Calibration-2, the Picture Flag
  bookkeeping, the strip/disc assembly and the final product cycle. Everything a page used to learn
  through a signal leaves through a `Sink` of callbacks, so the built-in chain and `pipe_fy2` drive
  the same code and produce byte-identical products.
- `app/products/calibration2.cpp` -- the Calibration-2 table and its integrity checks, in its own
  unit because the receiver, the L1B export and the verification tool all judge the same block.

Neither receiver owns a QObject. The decoder keeps the demodulator, the ingress queue, the frame
archive and the signals the windows subscribe to; a downlink no plugin claims still falls through to
that path, so removing a plugin degrades to the previous behaviour rather than to nothing.

## Building

Build instructions, the test list and the conventions are in `docs/DEVELOPMENT.md`; the plugin
contract is in `docs/PLUGINS.md`. The short version:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Plugins land in `build/bin/plugins`, language files in `build/bin/lang`. `QT_QPA_PLATFORM=offscreen`
runs the interface and the tests on a machine with no display.

Verified in this change on Windows 11 (MinGW 13.1, Qt 6.8.3) and Ubuntu 26.04 (WSL, Qt 6.10): host,
19 command-line tools, 5 input plugins (6 entries), one DSP module (30 stages), 10 pipeline plugins,
3 output modules (9 stages) and 14/14 tests.

One Windows detail worth knowing: a class in `nadir_core` that a page connects a signal to must be
declared with `NADIR_CORE_API` (core/include/nadir/core/Export.h). Without it, taking the address of
a member that lives in the DLL yields an import thunk, Qt compares that against the metaobject and
does not find the signal, and the connection silently does nothing:

```
QObject::connect: signal not found in nadir::ReceiverBridge
```
