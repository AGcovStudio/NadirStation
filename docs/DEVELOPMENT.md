# Working on the source

For using the program see `README.md`; for the plugin contract see `docs/PLUGINS.md`; for why the
code is shaped the way it is see `docs/ARCHITECTURE.md`. This file is the practical part: build,
test, where to put things, and the mistakes this project has already made once.

## Layout and the one dependency rule

```
sdk/        the plugin contract. No dependency on anything in this repository.
core/       nadir_core: registry, receiver bridge, text lookup, IQ file I/O.
dsp/        nadir_dsp: DSP primitives, Qt-free, used by the host and by plugins.
plugins/    sdr/ dsp/ outputs/ pipelines/   everything replaceable
app/        the application: ui/ decoder/ payload/ products/ support/
pipelines/  chains that are only wiring, as JSON
resources/  icon, maps, orbits, models, calibration references
lang/       interface text, one JSON per language
tests/      what can be decided without a device or a recording
tools/      command-line tools built from the same libraries as the host
scripts/    build, installer and release scripts
```

The rule is one-way: `app` → `core` + `sdk`; a plugin → `sdk` (+ `core` for the registry and text).
Nothing in `core`, `sdk` or `dsp` knows that a window exists. If a change makes that false, the
change is in the wrong place.

Every folder under `app/` is also an include path (`NADIR_APP_INCLUDE_DIRS`), so a file says
`#include "gk2adecoder.h"` and does not encode which folder it lives in. Moving a file between
subsystems is a `git mv` plus the CMake list, not a rewrite of every include.

## Building

### Windows (MinGW + Qt 6)

```sh
cmake -S . -B build-win -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64 \
      -DCMAKE_CXX_COMPILER=C:/Qt/Tools/mingw1310_64/bin/g++.exe \
      -DCMAKE_C_COMPILER=C:/Qt/Tools/mingw1310_64/bin/gcc.exe
cmake --build build-win -j 4
```

`C:/Qt/Tools/mingw1310_64/bin` must be on `PATH` for the build: `windres` (the resource compiler) is
not found through the toolchain path alone, and the failure looks like a missing `windres.exe`
rather than a compiler error.

### Linux / WSL (Qt 6)

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4        # -j 4, not $(nproc): the DSP translation units are memory-hungry
cd build && QT_QPA_PLATFORM=offscreen ctest --output-on-failure
```

Building from `/mnt/c` in WSL works but reads slowly (a full build is around 25 minutes); a clone
inside the Linux filesystem is faster if you build often.

### What a build produces

```
build/bin/NADIR_Station            the host
build/bin/plugins/*.dll|*.so       one module per family (5 inputs, DSP, 10 pipelines, 3 outputs)
build/bin/lang/*.json              interface text, read at start
build/bin/pipelines/*.json         the JSON chains
build/bin/NadirStation_*           the command-line tools
```

The plugins are found relative to the executable, so moving the build tree works as long as the
relative layout is kept.

## Tests

```sh
ctest --test-dir build --output-on-failure      # all of it
ctest --test-dir build -R dsp                   # one group
build/bin/plugin_smoke                          # the registry, entry by entry
```

| Test | What it decides |
|---|---|
| `GK2ATest`, `GK2ADatalink`, `GK2AE2E` | Viterbi, CADU, Reed-Solomon and the file layer against known codewords |
| `HritTest`, `ElektroTest` | the HRIT and ELEKTRO-L link layers on captured frames |
| `IqRecorderTest` | container round trip, including the WAV header written at close |
| `plugins.load_and_instantiate` | every plugin loads, every entry can be created and destroyed |
| `dsp.individual_stages` | one stage at a time on signals whose right answer is known |
| `dsp.framing` | bits↔bytes, CADU cutting, CRC rejection, decimation |
| `dsp.json_chain_bpsk` | a JSON chain end to end on a synthetic BPSK signal |
| `outputs.stages_and_chains` | each output stage writes what it claims |
| `ui.receiver_panel` | the Input list and its rows follow the plugins' declarations |
| `i18n.coverage` | every literal in the tree has an entry and every entry a translation |

A test that needs a display does not: everything runs under `QT_QPA_PLATFORM=offscreen`. There is
no captured FY-2 or GK-2A LRIT recording in the tree, so those two parses are covered by
construction and by compilation, not by a decode; if you have a recording, replaying it through
`--wav` and comparing products is the check that matters.

`tools/extract_strings.py` is also a gate: `--check` exits non-zero when a string has no entry (or
no translation), and it runs as the `i18n.coverage` test.

## Conventions

**Comments and identifiers are English.** The source, the commit messages, the documentation and the
log lines. Chinese exists in `lang/zh_CN.json` and in the user-facing translation only. A comment
that explains *why* is worth ten that restate the code; a comment that says what the next line does
is usually noise.

**Copyright header on every new file.** The project is AGPL-3.0 and the original work is not to be
re-attributed:

```
// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
```

**Interface text is a literal at the call site.** `nadir::tr_("Settings")` for a literal,
`nadir::tr(QString)` for text that is already a string (a plugin display name), `NADIR_TEXT("…")` in
a plugin to mark a name or field label. Never build a key at run time: the extractor cannot see it
and it silently falls back to English. Never translate a settings key or a file name.

**A device's knowledge belongs to its plugin.** The window asks `IReceiverPlugin::fields()` and
`ReceiverCaps`; it does not contain a branch per SDR. The same rule for downlinks: a chain decides
whether it claims a session (`matches`), the host does not keep a table of which plugin goes with
which satellite.

**Measure before you claim.** Several constants in this tree (the Gardner loop gain, the Costas
bandwidth, the ELEKTRO-L roll-off) are the result of sweeps recorded in the comment above them. If
you change one, put the measurement in the comment or do not change it.

## Debugging

- **The log.** `NadirStationDATA/Logs/` holds the runtime log; it is flushed around every start and
  stop, and the hang watchdog dumps thread stacks if the event loop stalls. When a pass decodes
  nothing, this is the first file to read.
- **The decoder page** shows every stage of the live chain with its counters. A stage that reports
  zero input is a wiring problem; one that reports input and no output is a parameter problem.
- **`--pipeline <id>`** runs a named chain instead of the one the satellite would choose. It is how
  a JSON chain is tested without changing the selection.
- **`--wav <file>`** replays a recording through the normal chain; `--page processing` opens a page
  without driving the interface.
- **IQ recording** (the record button) writes what the receiver delivered, so a decode problem can be
  separated from a reception problem by replaying the same samples.
- **`QT_QPA_PLATFORM=offscreen`** runs the interface headless; useful over SSH and for checking that
  a constructor does not crash.

### Windows: a signal that silently does nothing

A class in `nadir_core` that a page connects to must be exported with `NADIR_CORE_API`
(`core/include/nadir/core/Export.h`). Without it, taking the address of a member defined in the DLL
yields an import thunk; Qt compares that against the metaobject, does not find the signal, and the
connection quietly fails:

```
QObject::connect: signal not found in nadir::ReceiverBridge
```

The symptom is a receiver that runs, reports a rate, and never delivers a sample to the decoder. If
you add a QObject to `core`, export it.

## Where to add things

| You want to | Touch |
|---|---|
| a new SDR | `plugins/sdr/` only — see `docs/PLUGINS.md` |
| a new DSP step | `plugins/dsp/stages/<family>.cpp` + a table entry + a test |
| a new downlink that is only wiring | `pipelines/<name>.json` |
| a new downlink with bookkeeping | `plugins/pipelines/` + one unit under `app/payload/` |
| a new output | `plugins/outputs/` |
| a new page | `app/ui/` + `makeNavRail()` + one file in `app/mainwindow_*.cpp` |
| a new command-line tool | `tools/` (link the same libraries, do not copy code) |

## Before a change is done

1. `cmake --build build` is clean, no new warnings in the files you touched.
2. `ctest` passes; a new behaviour has a test, or a reason in the commit message why it cannot.
3. `python tools/extract_strings.py --check` passes (the text is in `lang/en.json` and translated).
4. Windows and Linux both build if the change touches anything platform-specific.
5. The commit message says what changed and why, in English, and names what was verified on which
   platform.
