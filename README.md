# HackRF Spectrum Waterfall (C++ / Qt)

A real-time spectrum analyzer and waterfall for the HackRF One. It uses the HackRF's firmware
**sweep mode** (the same technique as `hackrf_sweep`), so it can sweep anywhere from a few MHz
up to the full 1–6000 MHz range many times per second.

- Live spectrum trace with dB grid, peak marker, averaging and max hold
- Scrolling waterfall (Turbo colormap) with a time axis; level changes recolour the whole history
- Presets (FM, airband, ISM, ADS-B, Wi-Fi, full range) or any custom start/stop
- Bin widths from 312.5 kHz down to 4.9 kHz
- LNA / VGA / RF amp adjustable live while sweeping
- Hover readout (frequency, level, age); save the display as PNG
- `--demo` / "Simulated" source for working on the UI without hardware
- Settings persist between runs

## Build

Requirements: CMake ≥ 3.16, a C++17 compiler, Qt 6 (or Qt 5.12+), libhackrf.

**Debian / Ubuntu**
```bash
sudo apt install build-essential cmake qt6-base-dev libhackrf-dev hackrf
cmake -B build && cmake --build build -j
./build/hackrf_waterfall           # or: ./build/hackrf_waterfall --demo
```
(For Qt 5 use `qtbase5-dev` instead of `qt6-base-dev`.)

**Fedora:** `sudo dnf install cmake gcc-c++ qt6-qtbase-devel hackrf-devel`

**macOS (Homebrew)**
```bash
brew install cmake qt hackrf
cmake -B build -DCMAKE_PREFIX_PATH="$(brew --prefix qt)" && cmake --build build -j
```

**Windows (Visual Studio 2022/2026)**

Needs the "Desktop development with C++" workload (includes CMake and vcpkg). Then
*File → Open → Folder…* on this directory and pick the **x64 Debug** or **x64 Release** preset.

- `vcpkg.json` makes vcpkg build Qt, libusb and pthreads on first configure (allow ~30–60 min
  the first time; later builds reuse vcpkg's cache).
- vcpkg has no libhackrf port, so CMake downloads libhackrf (`HACKRF_GIT_TAG`) and compiles it
  into the app. Turn off `HACKRF_FETCH` to use an installed copy instead
  (`-DHACKRF_INCLUDE_DIR=… -DHACKRF_LIBRARY=…`).
- Pick the "demo, no hardware" launch target in the toolbar to run without a HackRF.
- To use a real HackRF, install the WinUSB driver for it once with [Zadig](https://zadig.akeo.ie/).

Command line (from a "x64 Native Tools" prompt with `VCPKG_ROOT` set):
`cmake --preset x64-release && cmake --build --preset x64-release`.

Run the DSP tests with `ctest --test-dir build` (no hardware or Qt needed).

## Listening

Double-click a signal in the waterfall or spectrum (or type a frequency in the Listen box) to hear it.
The HackRF can't sweep and listen at once, so the app switches it from sweep mode to continuous
streaming at 4.8 MS/s, tuned 500 kHz above the signal to keep the DC spike out of the audio. The
display becomes a live 4.8 MHz view around the signal with a marker showing the tuned channel;
double-clicking inside that view retunes instantly. **Back to sweep** (or changing the sweep range)
returns to the wide view.

- Modes: wide FM (broadcast; de-emphasis selectable: 75 µs for the Americas/Korea, 50 µs for
  Europe/Middle East/Asia), narrow FM (two-way radio), AM (airband, CB). A double-click starts with
  the band's usual mode, then **Auto-detect AM / FM** watches the signal for up to 10 s and switches
  to match: about 200 kHz wide means wide FM; for narrow signals it compares how much the strength
  varies (AM) with how much the frequency varies (FM), after subtracting what noise alone would
  cause. It needs a transmission at least 10 dB above the noise and gives no verdict for an idle
  carrier. Choosing a mode yourself cancels it.
- Push-to-talk radios: presets for FRS/GMRS, PMR446, MURS/marine/NOAA VHF, CB, amateur 2 m and
  70 cm, and UHF business sweep with 4.9 kHz bins so neighbouring channels show separately.
  Double-clicking a signal on a known channel (FRS/GMRS, MURS, PMR446, CB, marine, NOAA, business
  colour-dot channels, amateur calling frequencies) tunes exactly to it with its mode and shows its
  name, e.g. "Business (Red Dot)". In amateur, business and airband ranges it snaps to the band's
  channel grid and shows the band (channel plans in `src/channels.h`). Walkie-talkies only transmit while the button is held, so
  watch for short bursts in the waterfall, or turn on Max hold.
- Squelch mutes the audio while the channel power is below the threshold.
- Audio goes to the default output device via [miniaudio](https://miniaud.io/).
- DSP lives in `src/demod.h` (pure C++, tested by `tests/demod_test.cpp`).

## Bluetooth LE

**Scan for devices** in the Bluetooth LE box decodes advertisements from nearby phones, watches,
earbuds, beacons and trackers. The HackRF streams 8 MS/s around one advertising channel (37, 38 or
39; devices advertise on all three, so any one sees them all) and a bottom panel lists each device
heard (address, name, maker / type, signal level, packet count) plus a log of every packet with its
raw payload. Hover a device row to see its last payload.

- Decodes the LE 1M PHY on the advertising channels: GFSK demodulation, access-address search,
  de-whitening and CRC-24 check, so only intact packets are shown.
- Recognises common payloads: Apple (Find My, Nearby Info, AirPods, iBeacon, …), Google Fast Pair,
  Microsoft Swift Pair, Eddystone, Tile, Samsung SmartTag, exposure notifications.
- Not decoded: connections (data channels hop and are usually encrypted), extended-advertising
  payloads on secondary channels, the 2M and Coded PHYs, and Bluetooth Classic.
- Many phones use random addresses that change every ~15 minutes, so one phone can show up as
  several rows over time.
- At 2.4 GHz start with LNA 32 / VGA 24 and try the RF amp if few packets arrive.
- DSP lives in `src/ble.h` (pure C++, tested by `tests/ble_test.cpp`).

## DMR (digital two-way radio)

**Scan DMR** in the DMR box decodes DMR / MOTOTRBO bursts on one channel frequency (e.g. a business
or amateur repeater output). The HackRF streams 4.8 MS/s on the channel and a bottom panel shows a
summary (burst counts, the colour code in use) and a log of each burst: type, colour code, data type,
level and frequency error.

- Decodes the Tier I / II air interface: 4FSK demodulation at 4800 baud, sync detection for all four
  burst types (base/mobile, voice/data), symbol-timing recovery, and the SLOT Type (Golay 20,8 FEC)
  giving the **colour code** and data type. Only bursts that pass the sync and consistency checks are
  shown, so an empty channel reports nothing.
- **No audio.** Stage 1 recovers the frame metadata only. Source / talkgroup IDs (link-control / BPTC
  FEC) and voice are later stages; DMR voice additionally needs the patent-encumbered AMBE+2 vocoder,
  which is **not** included.
- Set the Frequency to a known DMR channel — the waterfall shows a ~12.5 kHz flat-topped carrier when
  one is transmitting. Mixed colour codes with no visible carrier mean there's no DMR there.
- Only unencrypted traffic; encrypted DMR is not decoded.
- DSP lives in `src/dmr.h` (pure C++, tested by `tests/dmr_test.cpp`).

## Signal finder

Tick **Find demodulable signals** (Signal finder box) and start a sweep. A **Signals found** panel lists
the signals in the swept range that this app can turn into audio — broadcast FM, airband, two-way/business,
marine, NOAA and ham voice bands — each with its guessed mode, channel or band name, level and how recently
it was seen. **Double-click a row to listen** (the same tune + auto-detect path as double-clicking the
waterfall).

- It smooths the sweep over time, finds humps standing clear of the noise floor, keeps only those inside a
  demodulable band (`channels::bandAt`), and tracks them across sweeps so brief transmissions persist for a
  moment and stale ones drop. A signal that stopped transmitting is greyed until it drops.
- It runs only while sweeping; it pauses while you listen or scan BLE/DMR (those retune the radio).
- Band-edge artifacts (the DC spike, filter roll-off) are ignored, but strong narrowband interference in a
  band can still be listed — double-click and the auto-detect will say "no clear signal" if it isn't real.
- DSP lives in `src/signalfinder.h` (pure C++, tested by `tests/signalfinder_test.cpp`).

## Hardware notes

- Sweep mode needs HackRF firmware 2017.02.1 or newer; update with `hackrf_spiflash` if
  `init_sweep` fails. The device box in the UI shows the firmware version.
- Linux permissions: if opening fails with `HACKRF_ERROR_NOT_FOUND`/access errors, install the
  udev rules from the `hackrf` package (or run once with sudo to confirm it's a permissions issue).
- Close other programs using the HackRF (GQRX, SDR++, `hackrf_sweep`) first.
- Start with LNA 16 / VGA 20 / amp off. Raise LNA first for weak signals; if strong signals produce
  "ghost" copies across the band, reduce gain or turn the amp off.
- Levels are uncalibrated dBFS (same scale as `hackrf_sweep`), not dBm.

## How it works

```
USB thread (libhackrf)                              GUI thread
──────────────────────                              ──────────
16 KiB blocks: [7F 7F | freq u64 | int8 I/Q …]
  └─ SweepAssembler (src/dsp.h)
       Hann window → radix-2 FFT → keep the two clean
       quarter-bands of each 20 MHz capture → place
       into one row covering start..stop
  └─ max-hold rows, emit ≤30 rows/s ──queued signal──▶ SpectrumWidget  (trace)
                                                     ▶ WaterfallWidget (history ring + QImage)
```

The radio is retuned by firmware in 20 MHz steps with a 7.5 MHz LO offset (INTERLEAVED style),
so the DC spike and filter edges never land in the kept bins. Sweeps that arrive faster than the
screen refreshes are max-held into one row, so short bursts aren't dropped. The waterfall keeps
per-pixel dB values (not colours), which is what lets level changes and window resizes re-render
the existing history.

| File | Purpose |
|---|---|
| `src/dsp.h` | FFT + sweep-block decoding (pure C++, unit-tested) |
| `src/hackrfsource.*` | libhackrf device control and USB callback (sweep mode) |
| `src/hackrfstream.*` | Continuous streaming base class: device control and the live spectrum display |
| `src/hackrflistener.*` | Listening: feeds the demodulator and audio output |
| `src/demod.h` | Filters, decimation and WFM / NFM / AM demodulation (pure C++, unit-tested) |
| `src/blescanner.*` | Bluetooth LE scanning on an advertising channel |
| `src/ble.h` | BLE GFSK demodulation, packet decoding and advertising-data parsing (pure C++, unit-tested) |
| `src/bleview.*` | BLE device table and packet log |
| `src/dmrscanner.*` | DMR scanning on one channel frequency |
| `src/dmr.h` | DMR 4FSK demodulation, sync, framing and colour-code decode (pure C++, unit-tested) |
| `src/dmrview.*` | DMR activity summary and burst log |
| `src/signalfinder.h` | Peak detection + signal tracking in the sweep (pure C++, unit-tested) |
| `src/signallistview.*` | The found-signals table |
| `src/audiooutput.*` | Audio playback with a lock-free buffer |
| `src/simulatedsource.*` | Synthetic signals for `--demo` |
| `src/spectrumwidget.*`, `src/waterfallwidget.*` | Rendering |
| `src/mainwindow.*` | Controls, presets, settings |
| `tests/dsp_test.cpp` | Feeds synthetic sweep blocks and checks tones land in the right bins |
