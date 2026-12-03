# Resto Raider

Free Windows utility that automatically adjusts screen gamma, contrast, shadow boost, and GPU vibrance for **ARC Raiders** (`PioneerGame.exe`): dark indoor scenes (e.g. Metro) -> stronger visibility boost, bright outdoor scenes -> smooth return to neutral. Offline, no account, no license, no telemetry, no game hooks or memory access.

**Status:** Core engine, process gate, smoothing, and HUD-safe sampling are unit-tested on Linux (`test_core`); Windows GUI, NVAPI/ADL vibrance, and `PioneerGame.exe` process monitoring are built via MSVC on `windows-latest` (`build.bat` or GitHub Actions).

## Key Improvements (v1.1.0)
1. **ARC Raiders-only process detection (`PioneerGame.exe`)**: Lightweight 1 Hz `CreateToolhelp32Snapshot` monitor activates Auto-Brightness only while `PioneerGame.exe` is running, and immediately restores original gamma and vibrance when the game exits or crashes.
2. **Smooth transitions & outdoor stability**:
   - **Asymmetric EMA** (`tau_darken_sec` 2.5 s, `tau_brighten_sec` 4.5 s) so entering dark areas responds cleanly while outdoor brightening resists flickering.
   - **Deadband / hysteresis** (`deadband` 6 luma units) ignores minor outdoor camera-pan variations while still saturating cleanly at `cal_dark` / `cal_bright`.
   - **Slew-rate limiting** (`max_gamma_per_sec` 0.35/s, etc.) prevents abrupt single-frame jumps.
3. **HUD-safe 5-region sampling + outlier rejection**:
   - Moves outer zones away from ARC Raiders' bottom-left health/shield bars, bottom-right weapon HUD, top-center compass, and top-right overlay (`12%` horizontal inset, `12%` / `58%` vertical).
   - Rejects isolated bright/dark spikes (e.g. flashlights/muzzle flashes) across regions.
4. **Localized Shadow Boost**: Raises deep darks (`0..100`) while keeping pure black (`0 -> 0`) and highlights natural, with a strict monotonicity guard for `SetDeviceGammaRamp`.
5. **Modular GPU Vibrance**:
   - **NVIDIA**: Dynamic `nvapi64.dll` (`NvAPI_GetDVCInfoEx` / `NvAPI_SetDVCLevelEx`).
   - **AMD**: Dynamic `atiadlxx.dll` (`ADL_Display_Color_Get` / `ADL_Display_Color_Set`).
   - **Intel / unsupported**: Reported honestly in the UI; original vibrance is always restored on exit.

## Building
See `docs/BUILD.md` for `build.bat` and GitHub Actions (`windows-latest` x64) instructions.
