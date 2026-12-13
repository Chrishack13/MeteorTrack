# MeteorTrack

**MeteorTrack** is a unified, single-panel Windows ground-station application for receiving, tracking, demodulating, error-correcting, and decoding **METEOR-M** weather satellite imagery.

It merges **SatDump's** real C++ DSP, demodulation, FEC error-correction, and MSU-MR image reconstruction engine with **Gpredict's** official `sgpsdp` SGP4/SDP4 orbital propagation and Doppler tracking engine into one native OpenGL/ImGui mission-control workspace.

---

## Architecture

```mermaid
flowchart LR
    A["RTL-SDR / Baseband IQ"] --> B["SatDump SplitterBlock"]
    B --> C["FFTPanBlock -> Interactive Spectrum & Waterfall"]
    B --> D["SatDump FreqShiftBlock (Lock-Safe NCO)"]
    G["Gpredict sgpsdp (SGP4/SDP4 + Doppler)"] -->|"Real-time Δf = -f0 * r_dot / c"| D
    D --> E["SatDump LivePipeline: psk_demod (QPSK / OQPSK)"]
    E --> F["Viterbi K=7 r=1/2 + NRZ-M + CCSDS Deframer + RS(255,223)"]
    F --> H["MSU-MR JPEG/MCU Decoder + SatDump RGB Composites"]
    B -->|"Live IQ Tap"| I["Comm Pipeline Visualizer (I/Q, Eye, Constellation, Bits, FEC)"]
```

---

## Key Features

### 1. Real SatDump Meteor DSP, FEC & Image Construction
Linked directly against SatDump's compiled C++ core (`satdump_core.dll`) and plugins (`meteor_support.dll`, `rtlsdr_sdr_support.dll`, `cpp_compos_support.dll`, `simd_sse41.dll`) — no DSP re-implemented from scratch:
- **METEOR-M2-x LRPT 72k (OQPSK)** (`meteor_m2-x_lrpt` — `psk_demod` → `ccsds_conv_concat_decoder` with Viterbi, NRZ-M, derandomizer, Reed-Solomon(255,223) I=4 → `meteor_msumr_lrpt`)
- **METEOR-M2-x LRPT 80k (OQPSK)** (`meteor_m2-x_lrpt_80k` — `psk_demod` → interleaved differential `meteor_lrpt_decoder` → `meteor_msumr_lrpt`)
- **METEOR-M2 LRPT 72k (QPSK)** (`meteor_m2_lrpt` — `psk_demod` → `meteor_lrpt_decoder` → `meteor_msumr_lrpt`)
- **METEOR HRPT 665.4k (PM L-Band)** (`meteor_hrpt`)
- **Full SatDump MSU-MR Image Reconstruction**: Huffman/IDCT JPEG decompression, scanline assembly, missing-line interpolation (`Fill Missing Lines`), Earth-curvature correction, and automatic RGB composites (`221`, `321`, `124`, `3b45`, `MCIR`, `MSA`, Thermal LUTs).
- Supports both **live RTL-SDR reception** and **offline baseband decoding** (`.wav`, `.c16`, `.cs16`, `.s8`, `.u8`, `.f32`, `.ziq`).

### 2. Real Gpredict (`sgpsdp`) Orbital Tracking & Doppler Mitigation
Compiles the official C orbital engine from [csete/gpredict](https://github.com/csete/gpredict) (`third_party/gpredict_sgpsdp/`):
- **World Ground-Track Map** with live sub-satellite point, visibility footprint circle, orbit path, and observer QTH marker.
- **Gpredict Polar Sky Radar** with AOS → TCA → LOS pass arc and elevation/azimuth grid.
- **Pass Predictor** with upcoming AOS (UTC), Max Elevation, Pass Duration, and Doppler sweep.
- **Lock-Safe Baseband NCO Doppler Compensation**: keeps the RTL-SDR hardware LO fixed (with optional **50 kHz DC-spike offset**) and applies continuous phase-coherent frequency shifting via SatDump's `dsp::FreqShiftBlock`, eliminating PLL retune glitches and Costas loop loss-of-lock.
- Also supports **Hardware Retune** mode, **Auto-Record on AOS**, and one-click **CelesTrak TLE updates**.

### 3. Single-Panel Mission Control & Communications Pipeline Visualizer
Everything runs inside one native high-DPI OpenGL window with VSync:
- **Interactive Spectrum Analyzer & Synced Waterfall**: mouse-wheel zoom (`1x`–`16x`), quick span presets (`Full`, `500k`, `250k`, `150k`), right-drag pan, click-to-tune, shaded Meteor passband filter, Peak Hold, hover crosshair, and instant-recolor Waterfall colormaps (`Turbo`, `GQRX`, `Viridis`, `Inferno`, `Classic`) with live colorbar legend.
- **End-to-End Communications Pipeline View** (compact or full-width **Comm Pipeline** view):
  - Stage 1: Baseband $I(t)/Q(t)$ waveform & Doppler NCO state
  - Stage 2: RRC ($\alpha = 0.5$) 2-Symbol Eye Diagram (I-Eye & Q-Eye)
  - Stage 3: Live QPSK / OQPSK Constellation & SNR (dB)
  - Stage 4: Soft-Decision LLR Bars, Demodulated Bits & Viterbi ($K=7, r=1/2$) Sync / BER
  - Stage 5: CCSDS Sync (`1A CF FC 1D`) Deframer & 4-Interleaver Reed-Solomon `RS(255,223)` bars
  - Stage 6: Decoded MSU-MR Image & RGB Composite Gallery with pan/zoom viewer

---

## Quick Start (Prebuilt Windows x64 Binary Included)

### Prerequisites
- Windows 10 / 11 (x64)
- [SatDump](https://github.com/SatDump/SatDump) installed at `C:\Program Files\SatDump` (provides `satdump_core.dll`, `meteor_support.dll`, `rtlsdr_sdr_support.dll`, resources, and LUTs)
- RTL-SDR dongle with WinUSB/Zadig driver (or any Meteor baseband IQ recording for offline decoding)

### Run
Double-click `run_meteortrack.bat` (or run from terminal):
```bat
run_meteortrack.bat
```
1. Enter your ground station coordinates under **Observer QTH** (bottom-left).
2. Click **Update TLEs** in the top bar to fetch the latest METEOR-M orbital elements from CelesTrak.
3. Choose your satellite (`METEOR-M2 4` / `M2 3` / `M2 2` / `M 2`), pipeline (`72k OQPSK`, `80k OQPSK`, `72k QPSK`, `HRPT`), and frequency (`137.9M` / `137.1M`).
4. Click **Start SDR** to inspect the RF spectrum/waterfall and **START RECEPTION** (or **Process Baseband...** for an existing recording).

---

## Building from Source (Windows / MSVC 2022)

### Fast Build Script
```bat
build_meteortrack.bat
```
Produces:
- `build\MeteorTrack.exe` — Main unified desktop application
- `build\MeteorTrackTests.exe` — Automated verification suite

### CMake Build
```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DSATDUMP_ROOT="C:/Program Files/SatDump"
cmake --build build --config Release
```

### Verification Suite
Run the automated tests (validates Gpredict SGP4 ephemeris, pass prediction, Doppler S-curve, SatDump Meteor pipelines, RTL-SDR plugin registration, and exact `FreqShiftBlock` Doppler cancellation sign):
```powershell
$env:PATH = "C:\Program Files\SatDump\bin;$env:PATH"
.\build\MeteorTrackTests.exe
```

---

## Project Structure

```text
.
├── build/
│   ├── MeteorTrack.exe            # Prebuilt Windows x64 application
│   └── MeteorTrackTests.exe       # Prebuilt verification suite
├── src/
│   ├── main.cpp                   # Win32 + OpenGL 3.2 host, DPI-aware VSync loop & SatDump GL hooks
│   ├── app_config.h / .cpp        # Persistent JSON config & Meteor satellite/pipeline presets
│   ├── gpredict_tracker.h / .cpp  # Gpredict SGP4/SDP4 wrapper, pass predictor, Doppler & CelesTrak TLEs
│   ├── meteor_receiver.h / .cpp   # Unified RTL-SDR + Doppler NCO + SatDump LivePipeline & MSU-MR controller
│   ├── spectrum_waterfall.h/.cpp  # Zoomable/pannable RF Spectrum Analyzer & instant-recolor Waterfall
│   ├── comm_pipeline_viz.h / .cpp # End-to-end digital communications pipeline visualizer (I/Q, Eye, Bits, FEC)
│   ├── ui_dashboard.h / .cpp      # Single-panel Mission Control UI
│   └── tests/test_engine.cpp      # 18 automated integration & DSP tests
├── third_party/
│   ├── gpredict_sgpsdp/           # Official Gpredict C SGP4/SDP4 engine (GPL-2.0-or-later)
│   ├── imgui_backends/            # Dear ImGui Win32 + OpenGL3 backends
│   └── compat/                    # Minimal Windows/VOLK/FFTW/GLib compatibility headers
├── CMakeLists.txt
├── build_meteortrack.bat
└── run_meteortrack.bat
```

---

## Credits & Licensing

- **SatDump** ([SatDump/SatDump](https://github.com/SatDump/SatDump)) — GPL-3.0
- **Gpredict `sgpsdp`** ([csete/gpredict](https://github.com/csete/gpredict)) — GPL-2.0-or-later
- **Dear ImGui** ([ocornut/imgui](https://github.com/ocornut/imgui)) — MIT
- **MeteorTrack** — Released under the **GNU General Public License v3.0 (GPL-3.0)**.
