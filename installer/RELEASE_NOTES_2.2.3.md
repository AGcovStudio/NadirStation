## NADIR Station 2.2.3

- Added direct USB reception for Airspy R2. Select **Airspy R2 (USB)** in **Live → Input**.
- The sample-rate selector starts with the R2's 2.5 and 10 MS/s presets and updates from the rates reported by the device. Manual rates are validated before streaming.
- Added Linearity and Sensitivity gain modes, live gain adjustment, and a bias tee control that defaults to off. Live spectrum, waterfall, SNR, satellite decoding, and IQ recording use the Airspy stream.
- The Airspy input loads libairspy at runtime. On Windows, use the x64 Airspy runtime as described in the [Airspy R2 setup instructions](https://github.com/AGcovStudio/NadirStation#airspy-r2). The installer can be used without the optional Airspy runtime.
