# NADIR Station

**Meteorological satellite reception and processing station**

By AGcov (BI2QYN) · Version 2.2.4 · [AGPL-3.0](LICENSE)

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

## Additional receivers and data pages

Choose AWS PFM, International DCP, FY-4A EWAIB or Inmarsat from the satellite selector. DCP and EWAIB have dedicated message views. The Inmarsat page shows channel activity and packet details.

For optional Inmarsat BGAN decoding on Windows, install Python 3.11 with the Python launcher. From a writable installation's `resources/inmarsat` directory, run the following commands. The second command downloads the required Annex C tables from ETSI. On Linux use `python3` in place of `py -3.11`.

```powershell
py -3.11 -m pip install -r DecBGAN/requirements.txt
py -3.11 setup_annex.py
```

## Reception

- Input sources include PlutoSDR over IP or USB, RTL-SDR, HackRF One, Airspy R2, USRP B210, SatDump SDR Server and recorded IQ (`.cs16`, `.cs8`, `.cu8`, `.wav`). To change the Pluto IP, open Settings → PlutoSDR network. The factory address is `192.168.2.1`.
- **Sample rate** lists presets for the active receiver. Choose **Manual** to enter a rate in MS/s. Each input remembers its manual rate until the application closes. File input uses the selected rate as a fallback for raw IQ when the recording has no rate metadata.
- Live displays a spectrum, waterfall, constellation, SNR trend and lock state. It also records IQ. HackRF offers independent RF amplifier, LNA and VGA controls. Frequency shift and DC Blocking are available in the receiver controls.
- Enable **Save decoded frames (CADU or native format)** in Settings to save `frames.cadu` for CCSDS downlinks or protocol-specific binary files for other downlinks.
- The Decoder page displays stage health, the loss funnel, scope traces and a status timeline.
- Logs and default images use `NadirStationDATA`. The image output location can be changed in Settings.

### Plan

In **Planning → Plan**, choose the receiver and click **ELEKTRO-L preset** or add individual rules. **Display time** follows the computer by default and can be changed to UTC or a city. **Rule time zone** controls when the entire schedule runs. The ELEKTRO-L preset uses UTC with a three-hour cycle, starting with HRIT at 00:00 and LRIT at 00:30, repeated eight times daily. Each window defines when the receiver listens. Actual transmissions can vary.

Use **Save rule** for edits and **Start plan** to arm the schedule. Keep the application open and the computer awake. On restart, the saved plan is paused. A stopped receiver pauses automation. Check Live and restart the plan after resolving a device fault.

### METEOR-M HRPT

Select **METEOR HRPT** at 1700 MHz. Start with 3 MS/s on a wideband receiver or 2.4 MS/s on RTL-SDR. Decoder shows the bit error rate measured on frame markers. The uncoded image payload can contain errors even while frame sync is stable.

The MSU-MR folder includes original 10-bit counts scaled by 64 in 16-bit PNGs, plus separate **Despeckled** infrared and RGB 221 display products. The live preview uses the same confidence-guided processing. In `MSUMR_LineQuality.csv`, rows start at 1. Weak bits have a normalized decision magnitude below 0.70. Weak-bit percentages and changed pixel counts cover channels 1, 2 and 5. A gap flag marks the first scan after a detected interruption.

For replay, filenames starting with `yyyy-MM-dd_HH-mm-ss` provide the UTC date for the instrument clock. Other filenames use the reception date.

### Decode a CADU recording

Open **CADU Decoder**, select a satellite and downlink, and choose the input file, output folder and export mode. The page accepts aligned, de-randomized 1024-byte CADUs from NADIR Station or SatDump. Each run writes to a new folder and reports frame counts and counter gaps by virtual channel.

| Downlink | Export |
|---|---|
| ELEKTRO-L LRIT / HRIT | Images and xRIT files, or xRIT files alone |
| GK-2A HRIT | Images and xRIT files, or xRIT files alone. Select a local key file for encrypted imagery. |
| GK-2A LRIT | Reassembled xRIT files |
| METEOR LRPT | Images and derived products |
| MetOp AHRPT | AVHRR images and products for the other instruments present in the recording |

For MetOp, open the exported `MetOp_Observation.json` through **Images → Import** to browse the decoded products.

### Airspy R2

Connect the R2 by USB, select **Airspy R2 (USB)** in **Live → Input**, and choose a satellite. Standard R2 rates are 2.5 and 10 MS/s. NADIR Station reads the rates reported by the device and offers **Manual** for entering a supported rate. Use **Linearity** or **Sensitivity** with the Airspy gain index (0–21). Enable the bias tee only for equipment designed to take antenna power.

The refreshed Windows installer includes the Airspy runtime. Use WinUSB and the Microsoft Visual C++ x64 runtime. Keep the bundled libusb beside the executable because libiio loads it before Airspy.

For Windows source builds, set `NADIR_AIRSPY_RUNTIME` to the folder containing the tested x64 SatDump runtime (airspy.dll, pthreadVC3.dll and libusb-1.0.dll) before running build_windows.bat. The installer requires the exact file hashes listed in installer/deploy-airspy.ps1. For custom builds use a compatible 64-bit [Airspy runtime](https://github.com/airspy/airspyone_host/releases). Put the runtime and its dependencies in a directory named `drivers/airspy` beside the executable, or set `NADIRSTATION_AIRSPY_DLL` to the full path of `airspy.dll`. An existing x64 SatDump installation can provide the runtime by pointing that variable at its `airspy.dll`. On Linux, install libairspy and its USB permissions rules.

### USRP B210

Install the [Ettus UHD runtime](https://files.ettus.com/manual/page_install.html) and matching B210 FPGA images, then connect the radio over USB 3. In **Live → Input**, select **USRP B210 (UHD)**. Select frontend **A (RX 1)** or **B (RX 2)** and the **RX2** or **TX/RX** connector on that frontend. The receiver uses one frontend at a time. Leave **Device serial** blank for automatic selection or fill it in to select a specific radio.

Choose **16-bit (sc16)** or **8-bit (sc8)** USB samples, select a satellite and sample rate, then click **Start Receiving**. Click **Start Decode** to decode the selected downlink. The decoder and recording metadata use the actual sample rate read back from UHD.

On Windows the application loads UHD from the application directory or the standard Ettus installation. On GNU/Linux make `libuhd.so` discoverable or specify the library path. Set `NADIRSTATION_UHD_DLL` to the absolute path for a custom installation. The source controls follow the [SatDump USRP implementation](https://github.com/SatDump/SatDump/blob/master/plugins/sdr_sources/usrp_sdr_support/usrp_sdr.cpp).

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
build_windows.bat
rem Requires Inno Setup.
make_installer.bat
```

The build produces `build\NADIR_Station.exe` with the Qt runtime and `resources\`. The installer is written to `dist\`.

## Build on GNU/Linux

```sh
sudo apt install build-essential cmake qt6-base-dev qt6-qpa-plugins libgl-dev pkg-config dpkg-dev
sudo apt install libiio-dev librtlsdr0 libhackrf0  # optional receiver support
./build_linux.sh
./build_linux.sh --deb
```

The prebuilt DEB targets Ubuntu 24.04 amd64. The default data directory is `$XDG_DATA_HOME/NadirStationDATA`, or `~/.local/share/NadirStationDATA` when `XDG_DATA_HOME` is unset. RTL-SDR and HackRF load their libraries at runtime. For USB permissions, install the udev rules from the `rtl-sdr` and `hackrf` packages as applicable.

## Files supplied separately

Use your own `EncryptionKeyMessage.bin` for encrypted GK-2A LRIT products. The Windows and source builds read it from `resources/gk2a/` next to the executable. Linux packages also look for it in the user's NADIR Station data directory. Recordings and generated observations are stored locally.

## Repository layout

| Directory | Contents |
|---|---|
| `src/` | Application and decoders |
| `tools/` | Diagnostic tools, threshold tests and product processing scripts |
| `resources/` | Maps, lookup tables, reference orbits, model and icons |
| `third_party/` | SGP4, OpenJPEG, libjpeg-turbo and PublicDecompWT |

## Licence and attribution

Copyright (C) 2026 AGcov (BI2QYN). The application is distributed under the [GNU Affero General Public License v3.0](LICENSE). See [Third-party notices](THIRD_PARTY_NOTICES.md) for the licences of bundled code and assets.

Satellite data belong to their operators. NADIR Station is intended for amateur reception and research. Consult official products, forecasts and alerts for safety and operational decisions.

Report problems and request features through [GitHub Issues](https://github.com/AGcovStudio/NadirStation/issues).
