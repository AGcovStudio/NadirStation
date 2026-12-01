# NADIR Station 2.2.0

- **FY-4B / FY-4C HRIT** adds DVB-S2 reception and IQ playback, a live FY-4 packets page, and TS/MPE exports. FY-4B also exports CADUs and available unencrypted HRIT files. Encrypted HRIT files are identified in the packet diagnostics.
- **METEOR-M LRPT** adds 72 ksym/s OQPSK reception and IQ playback with 137.100 MHz and 137.900 MHz presets, a live constellation, a live MSU-MR preview, and saved channel images. The decoder uses soft Viterbi, differential decoding and Reed–Solomon erasure recovery. Timestamp-aligned channels can also generate a false-colour image, a normalised digital-count difference and a band-validity mask.
- **GNU/Linux** adds an amd64 DEB for Ubuntu 24.04, a desktop entry and source-build packaging. [Issue #1](https://github.com/AGcovStudio/NadirStation/issues/1)
- **HackRF** adds independent RF amplifier, LNA and VGA controls. [Issue #5](https://github.com/AGcovStudio/NadirStation/issues/5)
- **DC Blocking** removes a narrow DC component from live and recorded IQ when enabled. [Issue #6](https://github.com/AGcovStudio/NadirStation/issues/6)
- **Export frames** saves validated CCSDS CADUs and native protocol frames for non-CCSDS downlinks. [Issue #7](https://github.com/AGcovStudio/NadirStation/issues/7)
- **SatDump SDR Server** is available as a remote IQ source in the Live page. [Issue #8](https://github.com/AGcovStudio/NadirStation/issues/8)
- **Settings** saves the PlutoSDR IP address between sessions. The default image and log directory is `NadirStationDATA`.

The Windows installer supports Windows 10 and 11 on x64. On Ubuntu 24.04 amd64, install with `sudo apt install ./nadirstation_2.2.0_amd64.deb`. Both installers can be checked against `SHA256SUMS.txt`.
