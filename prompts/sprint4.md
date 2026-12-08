# Sprint 4 — End-to-End Integration Harness, Logging Audit & MediaMonkey 2024 Qualification Suite

Implement Sprint 4 (`tests/qualify/`): an automated integration test harness and MediaMonkey 2024 qualification runbook that verifies mixed FLAC/DSF transitions, same-DAC contention release, live DAC switching, bit-perfect hardware mode verification, rotating log & DebugView output integrity, and restart stability across all three UX surfaces.

### Technical Requirements
1. **Mock Winamp Host Integration Harness (`tests/qualify/winamp_host_harness.cpp`, x86):**
   - Standalone 32-bit C++ test executable that loads `out_asio_bridge.dll` directly (acting as MediaMonkey's audio engine) and drives real playback transitions against `asio-bridge-host64.exe` / `host32.exe`:
     - Calls `Init()`, reads `%LOCALAPPDATA%\mm-asio-dsd-bridge\session.json`, verifies `GET /v1/state` and `POST /v1/log`.
     - Sends `POST /v1/track` for a synthetic `.dsf` file, calls `Open()`, feeds dummy PCM buffers into `Write()`, asserts `CanWrite()` paces near real time and `GetOutputTime()` advances monotonically, issues `Flush(5000)` (seek), `Pause(1)` / `Pause(0)`, and `Close()`.
     - Transitions `.dsf` -> PCM WAV/FLAC stream (WASAPI) -> `.dsf` back-to-back 3 times, verifying zero `AUDCLNT_E_DEVICE_IN_USE` errors and zero leaked `asio-bridge-host*.exe` zombie processes after each transition.
     - Issues `POST /v1/driver` mid-stream when 2 ASIO drivers are available (or re-targets the same `CLSID` in single-DAC test mode) and confirms clean host respawn + position continuity.
     - Calls `Quit()` and confirms `session.json` is removed and zero child processes remain.

2. **Automated Verification Script (`tests/qualify/verify_bridge.ps1`):**
   - Runs `asio-bridge-host64.exe --list-drivers` and `--probe` on each discovered ASIO driver, printing a clean capability matrix (64-bit vs 32-bit, Online/Offline, Native DSD rates, LSB1/MSB1, DoP carrier rates).
   - Runs `winamp_host_harness.exe` with `log_level = "Debug"` against a real `.dsf` (or `sacd-mmvfs` mounted `.dsf` track) and a synthetic `.dsf`.
   - **Log & Secret Audit:** Asserts `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\plugin.log` and `host.log` exist, contain non-empty lifecycle entries (DSF header parse, ASIO negotiation result, track handoff timing, final callback/underrun summary), and contain **zero** occurrences of the `session.json` bearer token.
   - Optional DebugView CLI capture check: if Sysinternals `dbgviewcli.exe` is on `PATH`, runs a bounded capture (`dbgviewcli --no-banner --duration 10 --max-lines 2000`) during the harness run and confirms `[MM-ASIO-BRIDGE]` lines appear cleanly.
   - Verifies zero leftover `asio-bridge-host64.exe` / `asio-bridge-host32.exe` processes after stop.

3. **Live MediaMonkey 2024 Qualification Checklist (`tests/qualify/QUALIFICATION_CHECKLIST.md`):**
   - Structured pass/fail verification runbook covering:
     1. Selecting `ASIO DSD Bridge` under *Tools -> Options -> Player -> Audio Output (Plug-ins)* and confirming **Crossfade** and **Remove Silence** are disabled.
     2. Playing a `sacd-mmvfs` virtual `.dsf` (both uncompressed DSD ISO and DST-compressed ISO) and confirming DAC front-panel / driver control panel displays `DSD64` (Native or DoP) with zero PCM conversion.
     3. Seeking, pausing, resuming, and letting a track run through EOF to confirm automatic advance to Track 2 and accurate play-count / elapsed-time tracking in MediaMonkey.
     4. Playing a mixed queue (`FLAC -> DSF -> FLAC -> DSF`) on the same USB DAC to verify clean WASAPI <-> ASIO handoff with zero device-in-use lockups or relay pops. Repeat with **PCM Output Device** set to that DAC's Windows playback endpoint, then to the Windows default device, and once with the stored device unplugged (expect the default device, a `Warn` in `plugin.log`, and the choice restored when it is plugged back in).
     5. Switching from USB DAC #1 to USB DAC #2 via the **Toolbar Menu Button** (UX Surface #1) mid-playback and confirming audio moves cleanly to DAC #2 at the same timestamp.
     6. Opening **Configure** (UX Surface #2), toggling `ForceDoP`, `silence_ms`, and **Log Level = `Debug`**, clicking **Open Logs Folder** and **ASIO Control Panel**, and confirming settings persist in `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` across a MediaMonkey restart.
     7. Clicking **Open Logs Folder...** from the Toolbar Menu (UX Surface #1) and verifying `plugin.log` + `host.log` open cleanly; optionally launching Sysinternals DebugView (with *Capture Win32* enabled, started before MediaMonkey Debug build) and confirming interleaved `[MM-ASIO-BRIDGE]` + MediaMonkey trace lines.
     8. Verifying `.dsf` tagging and cover-art edits in MediaMonkey continue working normally (confirming `f_dsd.dll` was untouched).

4. **Field Kit (extend `tools/field_kit/make_field_kit.ps1` from Sprint 0, see `docs/asio_dop_spec.md` Section 9):**
   - Add everything qualification needs to the manifest: `asio-bridge-host64.exe`, `asio-bridge-host32.exe`, `out_asio_bridge.dll`, `winamp_host_harness.exe`, the addon folder, `verify_bridge.ps1`, the checklist, and a synthetic `.dsf` generator.
   - `verify_bridge.ps1` writes `verify_bridge_<UTC timestamp>.json` (per-check pass/fail, driver capability matrix, harness exit code) and copies `plugin.log` and `host.log` beside it, so one folder can be brought back and committed under `docs/field_results/`.
   - The harness adds the Section 5.1 cases the unit tests cannot time for real: `Open()` with no notification (expects `"predicted"` or `"none"` and a `Warn` line), and a notification sent 300 ms after `Open()` (expects one in-place correction and continuous `GetOutputTime()`).

### Verification Gate
**Dev gate (dev machine):**
- Build `winamp_host_harness.exe` cleanly in `x86-release`.
- Run `ctest` for both `x64-release` and `x86-release`.
- `make_field_kit.ps1` produces the zip with every listed file. The harness and `verify_bridge.ps1` are NOT run here: they start playback on a real device.

**Field gate (test computer):**
- Provide exact commands to unpack the field kit and run `verify_bridge.ps1` against the installed USB DACs, then work through `QUALIFICATION_CHECKLIST.md` in MediaMonkey 2024.2.2.3223. Commit the results folder and the completed checklist under `docs/field_results/`.

**Result (2026-12-08):** dev gate passed. `winamp_host_harness.exe` builds in `x86-release`. `ctest --preset x86-release` is 155/155 and `ctest --preset x64-release` is 147/147. `make_field_kit.ps1` wrote `out/field-kit/mm-asio-dsd-bridge-field-kit.zip` with the harness, both hosts, the plugin, the addon, `verify_bridge.ps1`, the checklist, and `make_synthetic_dsf.ps1`. The harness and `verify_bridge.ps1` were not run on this machine. The field gate has not been run.
