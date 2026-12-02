# Plugin architecture

The application is a host: it owns the receiver loop, the ingress queue, the decode thread and the
windows. Everything that can be replaced lives in a plugin loaded at run time.

```
sdk/include/nadir/sdk/     the contract (IPipeline, IReceiver, IDspAlgorithm, IHost, payloads)
core/                      nadir_core: PluginRegistry, ReceiverBridge, I18n, IqFile
core/dsp/                  nadir_dsp: the DSP primitives (Qt-free)
plugins/sdr/               one module per input, each with its driver in drivers/
plugins/algorithms/        demodulators and FEC, addressed by id
plugins/pipelines/         one module per downlink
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

## The interfaces

| Interface | One per | The host calls |
|---|---|---|
| `IReceiver` | input device | `open`, `start`, `stop`, `setGainLive`, callbacks |
| `IPipeline` | downlink | `matches`, `configure(host, config)`, `start`, `process`, `flush`, `stop` |
| `IDspAlgorithm` | one processing stage | `configure(json)`, `process(Buffer in, Buffer out)`, `metrics` |
| `IHost` | the application | implemented by `NadirStationDecoder`; the only way out of a plugin |

`Buffer` is the unit between algorithm stages: `Iq` (complex samples), `Soft` (LLRs / soft symbols),
`Bits` (one bit per byte) or `Bytes`. Keeping four kinds instead of one packed format means a stage
never has to guess, and the cost is a `std::vector` per stage.

A pipeline reports page payloads with `IHost::event(topic, QVariant)` — `topic::kGgakStatus`,
`kDiagnostics`, and so on. Adding a page means adding a topic and a payload type, never a virtual
function.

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
| FY-2G/H S-VISSR | decoder (still the default path) |
| GK-2A LRIT / HRIT | decoder |
| ELEKTRO-L LRIT / HRIT | decoder |
| FY-4B / FY-4C HRIT | decoder |
| GOES GVAR | decoder |
| GOES SD | decoder |
| MetOp AHRPT | decoder |
| METEOR HRPT / LRPT | decoder |

The remaining chains sit in `nadirstationdecoder.cpp` and the `nadirstation*.cpp` split files. Their
size is the reason they are not ported yet: FY-2 carries the S-VISSR frame locker, calibration and
image assembly (about 1,500 lines of glue), GK-2A about 800, the rest 100–400 each. The seam they
need is in place and demonstrated; the work is mechanical but it is a lot of lines, and each one has
to keep its behaviour exactly, because these are the paths that produce the imagery.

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
