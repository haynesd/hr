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

Run the DSP test with `ctest --test-dir build` (no hardware or Qt needed).

## Listening

Double-click a signal in the waterfall or spectrum (or type a frequency in the Listen box) to hear it.
The HackRF can't sweep and listen at once, so the app switches it from sweep mode to continuous
streaming at 4.8 MS/s, tuned 500 kHz above the signal to keep the DC spike out of the audio. The
display becomes a live 4.8 MHz view around the signal with a marker showing the tuned channel;
double-clicking inside that view retunes instantly. **Back to sweep** (or changing the sweep range)
returns to the wide view.

- Modes: wide FM (broadcast, 75 µs de-emphasis), narrow FM (two-way radio), AM (airband). A mode is
  picked from the band when you double-click from the sweep; change it in the Listen box.
- Squelch mutes the audio while the channel power is below the threshold.
- Audio goes to the default output device via [miniaudio](https://miniaud.io/).
- DSP lives in `src/demod.h` (pure C++, tested by `tests/demod_test.cpp`).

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
| `src/hackrflistener.*` | Continuous streaming for listening; feeds the demodulator and live display |
| `src/demod.h` | Filters, decimation and WFM / NFM / AM demodulation (pure C++, unit-tested) |
| `src/audiooutput.*` | Audio playback with a lock-free buffer |
| `src/simulatedsource.*` | Synthetic signals for `--demo` |
| `src/spectrumwidget.*`, `src/waterfallwidget.*` | Rendering |
| `src/mainwindow.*` | Controls, presets, settings |
| `tests/dsp_test.cpp` | Feeds synthetic sweep blocks and checks tones land in the right bins |
