# NADIR Station

**Meteorological satellite reception and processing station**

By AGcov (BI2QYN) · Version 2.2.0 · [AGPL-3.0](LICENSE)

NADIR Station takes baseband from an SDR or recording on Windows and GNU/Linux. It demodulates the signal, synchronises and corrects frames, then produces imagery and Level-1 and Level-2 products.

## Supported downlinks

| Satellite | Link | Frequency | Modulation and coding |
|---|---|---|---|
| FY-2G / FY-2H | S-VISSR | 1687.5 MHz | BPSK 660 ksym/s, NRZ-M, PN sync |
| FY-4B | HRIT-II | 1679.000 MHz | DVB-S2 QPSK 6.0 Msym/s, LDPC 8/9 |
| FY-4C | HRIT | 1679.000 / 1680.000 MHz | DVB-S2 8PSK 4.3 / 5.7 Msym/s, LDPC 3/4 |
| GK-2A | LRIT | 1692.14 MHz | BPSK 128 ksym/s, Viterbi r=1/2, RS(255,223) |
| GK-2A | HRIT | 1695.4 MHz | QPSK 3 Msym/s, Viterbi r=1/2, RS(255,223) |
| ELEKTRO-L | LRIT | 1691.0 MHz | BPSK 294 ksym/s, Viterbi, RS |
| ELEKTRO-L | HRIT | 1691.0 MHz | OQPSK 1.15 Msym/s, Viterbi, RS |
| ELEKTRO-L | GGAK space-weather telemetry | 1693.0 MHz | PM/BPSK 5 kBd |
| GOES-N/O/P | GVAR | 1685.7 MHz | BPSK 2.111 Msym/s, NRZ-S |
| GOES-N/O/P | Sensor Data (SD) | 1676.0 MHz | BPSK 2.6208 Mbit/s, NRZ-M |
| MetOp | AHRPT | 1701.3 MHz | QPSK 2.33 Msym/s, Viterbi r=3/4, RS |
| METEOR-M | HRPT | 1700.0 MHz | PM / Manchester 665.4 kbit/s |
| METEOR-M | LRPT | 137.100 / 137.900 MHz | OQPSK 72 ksym/s, Viterbi r=1/2, RS(255,223) |

## Reception

- Input sources include PlutoSDR over IP or USB, RTL-SDR, HackRF One, SatDump SDR Server and recorded IQ (`.cs16`, `.cs8`, `.cu8`, `.wav`). To change the Pluto IP, open Settings → PlutoSDR network. The factory address is `192.168.2.1`.
- Live displays a spectrum, waterfall, constellation, SNR trend and lock state. It also records IQ. HackRF offers independent RF amplifier, LNA and VGA controls. Frequency shift and DC Blocking are available in the receiver controls.
- Enable **Save decoded frames (CADU or native format)** in Settings to save `frames.cadu` for CCSDS downlinks or protocol-specific binary files for other downlinks.
- The Decoder page displays stage health, the loss funnel, scope traces and a status timeline.
- Logs and default images use `NadirStationDATA`. The image output location can be changed in Settings.

## Products

- FY-2 S-VISSR provides calibrated VIS and IR brightness temperatures, false colour, overlays, regional products and L1B NetCDF export.
- FY-4 HRIT decodes the DVB-S2 link and saves transport stream data, MPE/IP captures, and session statistics. FY-4B also extracts CADUs and available unencrypted HRIT files. Encrypted records are identified and counted. The FY-4 packets page displays reception and transport statistics.
- GK-2A LRIT and HRIT provide full-disk imagery and ADD products such as schedules, text and charts. HRIT supports JPEG and JPEG 2000.
- ELEKTRO-L LRIT and HRIT provide xRIT imagery with wavelet, JPEG and T.4 decompression and L2 composites. The GGAK page shows physical telemetry and space-weather products.
- GOES GVAR provides visible and infrared products, composites and Block 0 telemetry. GOES SD provides stitched, calibrated scans and L2 processing through `tools/sd_l2.py`.
- MetOp AHRPT provides AVHRR, MHS, AMSU, IASI and ASCAT products. METEOR-M HRPT provides georeferenced MSU-MR imagery. METEOR-M LRPT saves channel images and, when matching scan times and bands are available, a false-colour composite, a normalised digital-count difference and a per-pixel band-validity mask.
- Globe displays GK-2A imagery and runs the experimental cloud-top nowcast offline. Passes provides SGP4 pass predictions, ground tracks, elevation and Doppler. System displays CPU, memory, disk and receiver status.

## Decoding thresholds

Earlier results use identical simulated baseband for NADIR Station and a conventional hard-decision receiver. The threshold is the Es/N₀ where the share of correct frames drops below 99%. The method and measurements are in [Measured decoding thresholds](docs/THRESHOLDS.md).

| Downlink | NADIR Station | Conventional decoder | Improvement |
|---|---:|---:|---:|
| GK-2A LRIT | −1.5 dB | 1.6 dB | 3.2 dB |
| ELEKTRO-L LRIT | −1.6 dB | 1.4 dB | 2.9 dB |
| GK-2A HRIT | 1.5 dB | 3.7 dB | 2.2 dB |
| ELEKTRO-L HRIT | 1.5 dB | 2.9 dB | 1.4 dB |
| MetOp AHRPT | 4.5 dB | 5.0 dB | 0.5 dB |
| FY-2G S-VISSR | −7.6 dB | 4.7 dB | 12.3 dB |

## Build on Windows

Use Qt 6 with the MinGW 64-bit kit and CMake 3.21 or later. [libiio](https://github.com/analogdevicesinc/libiio) enables PlutoSDR support.

```bat
rem Set QT_DIR, MINGW_DIR and LIBIIO_ROOT for your installation if needed.
scripts\build_windows.bat
rem Requires Inno Setup.
scripts\build_installer_2.2.0.bat
```

The build produces `build\NADIR_Station.exe` with the Qt runtime and `resources\`. The installer is written to `dist\`.

## Build on GNU/Linux

```sh
sudo apt install build-essential cmake qt6-base-dev qt6-qpa-plugins libgl-dev pkg-config dpkg-dev
sudo apt install libiio-dev librtlsdr0 libhackrf0  # optional receiver support
./scripts/build_linux.sh
./scripts/build_linux.sh --deb
```

The prebuilt DEB targets Ubuntu 24.04 amd64. The default data directory is `$XDG_DATA_HOME/NadirStationDATA`, or `~/.local/share/NadirStationDATA` when `XDG_DATA_HOME` is unset. RTL-SDR and HackRF load their libraries at runtime. For USB permissions, install the udev rules from the `rtl-sdr` and `hackrf` packages as applicable.

## Files supplied separately

Use your own `EncryptionKeyMessage.bin` for encrypted GK-2A LRIT products. The Windows and source builds read it from `resources/gk2a/` next to the executable. Linux packages also look for it in the user's NADIR Station data directory. Recordings and generated observations are stored locally.

## Repository layout

| Directory | Contents |
|---|---|
| `app/` | The application: `ui/` (pages and widgets), `decoder/` (host, threads), `payload/` (link layers), `products/` (calibration, projections, images), `support/` (orbit, logging) |
| `core/` | `nadir_core`: plugin registry, receiver bridge, interface text, IQ file helpers |
| `dsp/` | `nadir_dsp`: the DSP primitives, Qt-free |
| `sdk/` | The plugin contract: pipelines, inputs, stages, outputs, host services |
| `plugins/` | `sdr/` inputs, `dsp/` the default stage module, `pipelines/` downlinks, `outputs/` file/text/IQ/xRIT writers |
| `pipelines/` | Chains that are only wiring, as JSON |
| `lang/` | Interface text, one JSON file per language |
| `tools/` | Diagnostic tools, threshold tests and product processing scripts |
| `resources/` | Maps, lookup tables, reference orbits, model and icons |
| `third_party/` | SGP4, OpenJPEG, libjpeg-turbo and PublicDecompWT |

## Plugins

Inputs, downlinks, DSP stages and outputs are modules loaded at run time from `plugins/` beside the
executable; a chain that is only a sequence of known stages is a JSON file in `pipelines/` instead
of code. The application itself contains the receive loop, the queue and the windows. A missing
plugin is reported in the log and the rest still runs.

Shipped in this tree: 5 input plugins (6 entries), 10 downlinks, 30 DSP stages and 9 output stages. The stages cover
the parts a chain is described in -- filters, timing (M&M and Gardner), carrier loops (BPSK and
QPSK), mapping and differential decoding, frame sync, convolutional/Viterbi/BCJR, the CCSDS
randomiser and Reed-Solomon. A chain can end in an
output — `output.file`, `output.bits`, `output.text`, `output.jsonl`, `output.iq.wav`,
`output.iq.cs16`, `output.xrit.file`, `output.xrit.image` — and `--pipeline <id>` runs a JSON chain
whatever its match rules say, which is how `pipelines/iq-recorder.json` records a pass and
`pipelines/lrit-frontend.json` dumps the demodulated bits.

Documentation, by audience:

| Document | For |
|---|---|
| [Plugin architecture](docs/ARCHITECTURE.md) | why the code is split the way it is, and where each downlink lives |
| [Writing a plugin](docs/PLUGINS.md) | adding an SDR, a stage, a downlink or an output, with a worked receiver example |
| [Working on the source](docs/DEVELOPMENT.md) | building, testing, conventions, debugging, where to put things |
| [Measured decoding thresholds](docs/THRESHOLDS.md) | the Es/N₀ each service needs, and how it was measured |
| [Interface languages](docs/LANGUAGES.md) | the language file format and the translation rules |

## Licence and attribution

Copyright (C) 2026 AGcov (BI2QYN). The application is distributed under the [GNU Affero General Public License v3.0](LICENSE). See [Third-party notices](THIRD_PARTY_NOTICES.md) for the licences of bundled code and assets.

The plugin architecture, the DSP stage split, the output modules and the interface language files
were contributed by **6467** (2026).

Satellite data belong to their operators. NADIR Station is intended for amateur reception and research. Consult official products, forecasts and alerts for safety and operational decisions.

Report problems and request features through [GitHub Issues](https://github.com/AGcovStudio/NadirStation/issues).
