# Plugin architecture

The application is a host: it owns the receiver loop, the ingress queue, the decode thread and the
windows. Everything that can be replaced lives in a plugin loaded at run time.

```
sdk/include/nadir/sdk/     the contract (IPipeline, IReceiver, IDspAlgorithm, IHost, payloads)
core/                      nadir_core: PluginRegistry, ReceiverBridge, I18n, IqFile
core/dsp/                  nadir_dsp: the DSP primitives (Qt-free)
plugins/sdr/               one module per input, each with its driver in drivers/
plugins/dsp/               the default DSP module: one entry per stage
plugins/pipelines/         one module per downlink that needs its own code
pipelines/                 chains that are just wiring, as JSON
lang/                      interface text (see docs/LANGUAGES.md)
tests/                     what can be decided without a device or a recording
```

## Why Qt plugins

Every plugin is a `QObject` with `Q_PLUGIN_METADATA`; the host finds it with `QPluginLoader` and
casts it to the interface. That keeps the existing `QObject`/signal style, needs no hand-written
`LoadLibrary`, and gives a clean failure path: a plugin built for another SDK is refused by an ABI
number rather than crashing through a shifted vtable.

The price is that a plugin must be built with the same compiler and Qt version as the host. For an
application distributed as one package that is already true; `build_windows.bat` and
`build_linux.sh` build host and plugins together.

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
| `IDspStage` | one processing step | `configure(json)`, `process(Buffer in, Buffer out)`, `metrics` |
| `IPipeline` | a downlink (DLL or JSON) | `matches`, `configure(host, config)`, `start`, `process`, `flush`, `stop` |
| `IHost` | the application | implemented by `NadirStationDecoder`; the only way out of a plugin |

`Buffer` carries one of four kinds between stages: `Iq` (complex samples), `Soft` (soft symbols or
LLRs), `Bits` (one bit per byte) or `Bytes`. Each stage declares what it accepts and produces, and
the chain runner checks the declared kinds before the first sample, so a mis-wired file names the
stage that does not fit instead of failing silently later.

A pipeline reports page payloads with `IHost::event(topic, QVariant)` — `topic::kGgakStatus`,
`kDiagnostics`, and so on. Adding a page means adding a topic and a payload type, never a virtual
function.

## The default DSP module

`plugins/dsp` is the "big DSP DLL": every stage a chain is built from, addressed by id.

| Stage | What it is |
|---|---|
| `fir.rrc` | root-raised cosine matched filter, tap spacing from the sample and symbol rates |
| `agc.power` | power normalisation |
| `mixer.nco` | fixed frequency shift, for a known tuning offset |
| `timing.mm` | Mueller & Muller symbol clock, from the decisions |
| `costas.bpsk` | decision-directed BPSK carrier loop, second order |
| `slicer.soft`, `slicer.bits` | symbols to soft values or hard bits |
| `demod.psk`, `demod.qpsk` | the measured composite demodulators, kept whole |
| `fec.viterbi.r12`, `fec.bcjr.k7` | the CCSDS rate-1/2 K=7 decoders |
| `map.bpsk`, `conv.k7.enc`, `interleave.block`, `deinterleave.block` | transmitter side, for loopback tests |

`demod.psk` and `demod.qpsk` stay whole on purpose: their carrier and timing loops share state, and
splitting one object into two stages that each own half a loop would be a worse design than the one
already measured against the recordings.

A separate plugin may register the same id; the registry takes the last one, so a new decoder can be
tried without rebuilding this module.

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
selected, which is what the bench chain does.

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
| FY-2G/H S-VISSR | decoder (still the default path) |
| GK-2A LRIT | decoder (still the default path) |

The two that remain are the ones that share the S-VISSR picture assembler: frame locker, calibration,
line assembly and the manifest writer (about 2,300 lines between them). Moving them means first
lifting that assembler into `core` as a product service, because it is the same code for both --
`tryCompleteImage`, `feedLine`, `writeSessionManifest` and the strip/disc bookkeeping. Until that is
done they keep running exactly as before: the plugin registry is asked first, and a downlink no
plugin claims falls through to the chain compiled into the decoder, which is what the two above do.

## Building

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Plugins land in `build/bin/plugins`, language files in `build/bin/lang`. `QT_QPA_PLATFORM=offscreen`
runs the interface and the tests on a machine with no display.

Verified on Ubuntu (WSL) with Qt 6.10: host, 19 command-line tools, 5 input plugins, 2 algorithm
plugins and 1 pipeline plugin build, and 8/8 tests pass. The Windows build uses the same CMake and
the same compiler for host and plugins; it has not been run in this change.
