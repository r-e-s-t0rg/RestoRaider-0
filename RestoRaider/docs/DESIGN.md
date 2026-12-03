# Design

**Technology:** C++17 with raw Win32 (no frameworks, no runtime installs, no external GPU SDK headers). The engine (`core/`) has no OS dependencies and is unit-tested off-Windows; `win/` is a thin Windows layer around it.

| Module | Where |
|---|---|
| RegionSampler / BrightnessAnalyzer | `core/rr_core.h` (`computeRegions`, `regionMedianBGRA`, `robustWeightedBrightness`) |
| 3-Stage Smooth Engine & Config | `core/rr_engine.h` (`Settings`, `sanitize`, `loadSettings`, `saveSettings`, `Engine`) |
| Process Gate State Machine | `core/rr_process.h` (`exeNameEquals`, `ProcessGate`) |
| Tray Logic | `core/rr_tray.h` (`trayMenuModel`, `trayTooltip`, `autostartCommandLine`) |
| Screen Capture | `win/main.cpp` `Capture` (one reused 64x64 DIB; zero per-tick allocation) |
| Gamma Ramp Controller | `win/main.cpp` `Display` + `rr::buildRamp` (with crash-recovery lock) |
| GPU Vibrance Backend | `win/vibrance.h` (`NvApiVibranceBackend`, `AdlVibranceBackend`, `UnsupportedVibranceBackend`) |
| ARC Raiders Process Monitor | `win/process_monitor.h` (`ArcRaidersMonitor` via `CreateToolhelp32Snapshot`) |

## Sampling & HUD Exclusion
- `SamplingMode::HudSafe` (default): Places the 4 outer zones at `12%` horizontal inset and `12%` / `58%` vertical positions, avoiding ARC Raiders' bottom-left health/shield bars, bottom-right weapon/ammo HUD, top-center compass, and top-right telemetry.
- `SamplingMode::LegacyCorners`: Original `5%` edge inset.
- `robustWeightedBrightness`: Computes the inter-region median and excludes any zone deviating by more than `outlier_threshold` (default `60` luma units).

## 3-Stage Temporal Smoothing
1. **Asymmetric EMA**: `alpha = 1 - exp(-dt / tau)` with `tau_darken_sec` (default `2.5 s`) and `tau_brighten_sec` (default `4.5 s`).
2. **Deadband / Hysteresis**: Ignores filtered brightness changes within `±deadband` (default `6.0` luma) while allowing full saturation at `cal_dark` and `cal_bright`.
3. **Slew-Rate Limiting**: Caps per-tick parameter changes (`max_gamma_per_sec = 0.35`, `max_contrast_per_sec = 0.12`, `max_vibrance_per_sec = 20.0`, `max_shadow_per_sec = 20.0`).
