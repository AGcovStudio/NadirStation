## NADIR Station 2.2.2

### METEOR-M HRPT

- A new carrier loop, fractional-delay Manchester filter and early/late clock recovery improve reception during fades. Frame acquisition uses soft correlation across successive markers. The receiver searches for the carrier again after a sustained loss of sync.
- Live shows measured constellation samples. Decoder reports marker bit errors and lock losses.
- MSU-MR keeps all six received channels and adds despeckled 10.8 µm infrared and RGB 221 images. These display products use bit confidence and nearby pixels to estimate isolated errors. The line-quality CSV records weak bits, changed pixels and interruptions.
- File playback reads the UTC date from standard IQ filenames and selects the available orbital elements closest to the pass.

### Receiver controls

- Sample rate presets follow the selected receiver. Manual rates are remembered separately for each input during a session. RTL-SDR requests above 2.4 MS/s are passed to the driver up to 3.2 MS/s.
- The Windows installer supports Windows 10 and 11 x64. B210 reception requires the Ettus UHD runtime.

### Replay test

A 171.5-second 3 MS/s recording produced 996 MSU-MR scan lines, up from 950 on the previous decoder. The result depends on the recording. This uncoded downlink can retain frame sync while individual pixels still contain errors.
