# Measured decoding thresholds

## Method

Each test starts with noise-free simulated IQ in the downlink format. The CCSDS tests use CADUs, dual-basis RS(255,223), depth-4 interleaving, CCSDS randomisation, a K=7 convolutional code and RRC pulse shaping. MetOp uses puncturing at rate 3/4. The FY-2 test uses full S-VISSR frames with the PN preamble, 12 sectors, CRC-16, filler and NRZ-M. The generator adds a small carrier frequency offset and randomises carrier phase and symbol timing.

The generator adds white noise at each specified Es/N₀ and writes 16-bit IQ. Both NADIR Station (`tools/threshold_probe.cpp`) and the conventional hard-decision receiver process the same file.

- For CCSDS, NADIR Station counts frames that pass Reed–Solomon. The conventional receiver's output is compared byte for byte with the transmitted frames.
- For S-VISSR, an accepted frame has a valid DOC identifier and at least four valid sector identifiers, with up to two bit errors per identifier. Both receivers use this acceptance criterion.
- Each receiver's count is divided by its own count on the noise-free file. The threshold is the Es/N₀ where recovery falls below 99%, linearly interpolated between the adjacent measurements.

## Results

| Downlink | NADIR Station threshold | Conventional threshold | Improvement |
|---|---|---|---|
| GK-2A LRIT | -1.5 dB | 1.6 dB | +3.2 dB |
| ELEKTRO-L LRIT | -1.6 dB | 1.4 dB | +2.9 dB |
| MetOp AHRPT | 4.5 dB | 5.0 dB | +0.5 dB |
| GK-2A HRIT | 1.5 dB | 3.7 dB | +2.2 dB |
| ELEKTRO-L HRIT | 1.5 dB | 2.9 dB | +1.4 dB |
| FY-2G S-VISSR | -7.6 dB | 4.7 dB | +12.3 dB |

The simulated MetOp AHRPT stream uses the downlink's 3/4 puncturing and inverted G2 output. Both decoders recovered frames in this format from a recording made on the same receiver.

`≤` means the frame recovery rate stayed above 99% at the lowest SNR tested.

## Measurements by SNR

### GK-2A LRIT (236 transmitted frames)

| Es/N0 (dB) | NadirStation | Conventional decoder |
|---|---|---|
| 3.00 | 100.0% | 100.0% |
| 2.00 | 100.0% | 100.0% |
| 1.00 | 100.0% | 97.4% |
| 0.50 | 100.0% | 86.6% |
| 0.00 | 100.0% | 67.7% |
| -0.25 | 100.0% | 57.3% |
| -0.50 | 100.0% | 31.0% |
| -0.75 | 100.0% | 12.9% |
| -1.00 | 100.0% | 5.6% |
| -1.50 | 100.0% | 0.0% |
| -1.75 | 94.0% | 0.0% |
| -2.00 | 10.6% | 0.0% |
| -2.50 | 0.0% | 0.0% |
| -3.50 | 0.0% | 0.0% |

### ELEKTRO-L LRIT (360 transmitted frames)

| Es/N0 (dB) | NadirStation | Conventional decoder |
|---|---|---|
| 3.00 | 100.0% | 99.7% |
| 2.00 | 100.0% | 99.7% |
| 1.00 | 100.0% | 98.6% |
| 0.50 | 100.0% | 94.1% |
| 0.00 | 100.0% | 70.9% |
| -0.25 | 100.0% | 62.2% |
| -0.50 | 100.0% | 32.5% |
| -0.75 | 100.0% | 19.6% |
| -1.00 | 100.0% | 6.2% |
| -1.50 | 100.0% | 0.0% |
| -1.75 | 96.7% | 0.0% |
| -2.00 | 6.4% | 0.0% |
| -2.50 | 0.0% | 0.0% |
| -3.50 | 0.0% | 0.0% |

### MetOp AHRPT (1710 transmitted frames)

| Es/N0 (dB) | NadirStation | Conventional decoder |
|---|---|---|
| 8.00 | 100.0% | 100.0% |
| 7.00 | 100.0% | 99.9% |
| 6.00 | 100.0% | 99.9% |
| 5.00 | 100.0% | 99.4% |
| 4.75 | 99.9% | 96.4% |
| 4.50 | 99.8% | 69.2% |
| 4.25 | 86.9% | 13.5% |
| 4.00 | 16.6% | 0.1% |
| 3.50 | 0.0% | 0.0% |
| 2.50 | 0.0% | 0.0% |

### GK-2A HRIT (1100 transmitted frames)

| Es/N0 (dB) | NadirStation | Conventional decoder |
|---|---|---|
| 7.00 | 100.0% | 100.0% |
| 6.00 | 100.0% | 100.0% |
| 5.00 | 100.0% | 100.0% |
| 4.00 | 100.0% | 100.0% |
| 3.00 | 100.0% | 96.4% |
| 2.50 | 100.0% | 90.8% |
| 2.25 | 100.0% | 83.7% |
| 2.00 | 100.0% | 63.3% |
| 1.75 | 100.0% | 35.4% |
| 1.50 | 100.0% | 6.4% |
| 1.25 | 71.6% | 0.0% |
| 1.00 | 5.1% | 0.0% |
| 0.50 | 0.0% | 0.0% |
| -0.50 | 0.0% | 0.0% |

### ELEKTRO-L HRIT (844 transmitted frames)

| Es/N0 (dB) | NadirStation | Conventional decoder |
|---|---|---|
| 7.00 | 100.0% | 99.4% |
| 6.00 | 100.0% | 100.0% |
| 5.00 | 100.0% | 100.0% |
| 4.00 | 100.0% | 99.1% |
| 3.00 | 100.0% | 99.9% |
| 2.00 | 100.0% | 90.5% |
| 1.75 | 100.0% | 63.7% |
| 1.50 | 99.9% | 14.1% |
| 1.25 | 57.2% | 0.0% |
| 1.00 | 3.6% | 0.0% |
| 0.50 | 0.0% | 0.0% |
| -0.50 | 0.0% | 0.0% |

### FY-2G S-VISSR (61 transmitted frames)

| Es/N0 (dB) | NadirStation | Conventional decoder |
|---|---|---|
| 12.00 | 100.0% | 100.0% |
| 11.00 | 100.0% | 100.0% |
| 10.00 | 100.0% | 100.0% |
| 9.00 | 100.0% | 100.0% |
| 8.00 | 100.0% | 100.0% |
| 7.00 | 100.0% | 100.0% |
| 6.00 | 100.0% | 100.0% |
| 5.00 | 100.0% | 100.0% |
| 4.00 | 100.0% | 96.7% |
| 3.50 | 100.0% | 96.7% |
| 3.00 | 100.0% | 88.3% |
| 2.50 | 100.0% | 85.0% |
| 2.00 | 100.0% | 70.0% |
| 1.50 | 100.0% | 55.0% |
| 1.00 | 100.0% | 33.3% |
| 0.50 | 100.0% | 21.7% |
| 0.00 | 100.0% | 11.7% |
| -0.50 | 100.0% | 5.0% |
| -1.00 | 100.0% | 0.0% |
| -2.00 | 100.0% | 0.0% |
| -3.00 | 100.0% | 0.0% |
| -4.00 | 100.0% | 0.0% |
| -5.00 | 100.0% | 0.0% |
| -6.00 | 100.0% | 0.0% |
| -7.00 | 100.0% | 0.0% |
| -8.00 | 98.4% | 0.0% |
| -9.00 | 83.6% | 0.0% |
| -9.25 | 77.0% | 0.0% |
| -9.50 | 57.4% | 0.0% |
| -10.00 | 44.3% | 0.0% |
| -10.25 | 27.9% | 0.0% |
| -10.50 | 6.6% | 0.0% |
| -11.00 | 1.6% | 0.0% |

