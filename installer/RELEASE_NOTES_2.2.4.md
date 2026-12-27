## NADIR Station 2.2.4

### Airspy R2 startup fix

The refreshed Windows installer includes the x64 Airspy runtime and a compatible libusb shared with PlutoSDR. An older libusb could prevent Airspy from loading even when Windows recognized the device. Close NADIR Station and run the new setup over your existing installation. Keep the WinUSB device driver. The version remains 2.2.4.

### Updated Windows installer and source

The first 2.2.4 installer and source archive omitted features from the local build. Download the updated installer and run it over your existing installation. The version number stays at 2.2.4. Check the installer against the new SHA256SUMS.txt.

- Receive AWS PFM and inspect International DCP and FY-4A EWAIB messages on dedicated data pages.
- View Inmarsat BGAN carrier activity, constellations and packet details. This optional decoder needs Python 3.11 and ETSI Annex C tables. See the README for setup.
- Includes the local FY-4B HRIT-II frame recovery code, Pluto IQ8 support (requires a board-side sender) and USRP B210 receiver options. No reception threshold improvement is claimed.

GK-2A keys remain local. The installer contains no keys or recordings.

### Plan

Open **Planning → Plan** to schedule receiver and decoder changes. Choose a one-time window or repeat daily, hourly, or every three hours. The page shows the next transition, a six-hour timeline, and an activity log. It checks for overlapping enabled rules and finalizes the previous reception before starting the next one.

**ELEKTRO-L preset** uses eight three-hour cycles per UTC day at 1691 MHz. The first window selects HRIT from 00:00 to 00:30 UTC, then LRIT until 03:00 UTC. These are listening windows. Actual broadcasts may be shorter or skipped.

The display follows the computer time zone by default. Select a city or UTC to change the display independently of the schedule. The preset uses UTC for its rules.

Choose the receiver, review the rules, then click **Start plan**. Leave the application running and the PC awake. Rules are saved locally. Each new application session starts with the plan paused.
