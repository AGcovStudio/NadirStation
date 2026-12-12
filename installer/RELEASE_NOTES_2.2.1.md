## NADIR Station 2.2.1

- Added **CADU Decoder** for saved CADU recordings from NADIR Station or SatDump. Select a downlink, input file, output folder and export mode, then review per-channel frame counts and gaps.
- Added offline MetOp AHRPT products, including AVHRR and other instruments carried in the recording. Two MetOp-B recordings were used to verify image export. Fixed a crash that occurred when the AVHRR decoding worker exited.

- Added USRP B210 as a Live input over USB with the Ettus UHD runtime. Select the RX frontend, antenna port, and USB sample format. The decoder and IQ recorder use the sample rate reported by the radio.
- Updated the Settings footer and receiver status. The FY-2 radiometric calibration card appears for FY-2 targets and reads observations stored under the satellite folder.
- Fixed gaps in the live spectrum when FFT windows cross IQ block boundaries.

The Windows installer supports Windows 10 and 11 x64. Install Ettus UHD separately to use a B210. The receiver was tested with simulated IQ and the official UHD runtime's no-device handling. Physical B210 reception has yet to be verified.
