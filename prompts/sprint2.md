# Sprint 2 — 32-bit Winamp `out_asio_bridge.dll`, WASAPI Sink, Loopback HTTP, Logging & Win32 Config Dialog

Implement Sprint 2 (`src/plugin/`, compiled strictly as 32-bit `x86`): the MediaMonkey output plugin `out_asio_bridge.dll` implementing Winamp's `Out_Module` ABI, a local WASAPI `IAudioClient` sink for non-DSF PCM playback, the Named Pipe DSD host controller, the loopback HTTP control server (including `/v1/log` and `/v1/open-logs`), `plugin.log` + DebugView instrumentation, and UX Surface #2 (the Win32 `Config()` dialog).

Follow `@docs/asio_dop_spec.md` Sections 5, 6, 7, and 8 strictly.

**Precondition:** `docs/mm_host_behavior.md` exists (Section 9.1 probe results from the test computer). If it records that MediaMonkey keeps the output open across a track boundary involving a `.dsf`, stop and revise Section 5 before implementing this sprint.

### Technical Requirements
1. **Winamp Output Plugin Export & Logging (`src/plugin/out_module.cpp`, `src/plugin/out_asio_bridge.def`):**
   - Export `winampGetOutModule` cleanly with no name mangling (`OUT_VER = 0x10`).
   - Description string: `"ASIO DSD Bridge (Direct DSF / WASAPI PCM)"`.
   - Resolve `asio-bridge-host64.exe` / `asio-bridge-host32.exe` install path from `HKLM\SOFTWARE\WOW6432Node\mm-asio-dsd-bridge\InstallDir` (with fallback to DLL directory for dev testing).
   - Load `asio-bridge.json` from `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` and initialize `Logger` to `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\plugin.log` at `config.log_level`.
   - Log diagnostic milestones: track handoff timing (`POST /v1/track` vs `Open()` delta in ms), `.dsf` vs WASAPI routing decision, WASAPI teardown + `settle_ms` sleep, Winamp `Flush`/`Pause`/`Close` transitions, HTTP status errors (never logging `X-Bridge-Token`), and live DAC switch sequences.

2. **Local WASAPI PCM Sink (`src/plugin/wasapi_sink.hpp/.cpp`):**
   - Implement a lightweight, self-contained Windows WASAPI `IAudioClient` sink (`IMMDeviceEnumerator` default multimedia render endpoint) supporting `Shared` mode (with `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY` so arbitrary sample rates/bit depths play cleanly) and `Exclusive` mode (per `config.wasapi_mode`).
   - Support `Write`, `CanWrite`, `Flush`, `Pause`, `SetVolume` (0..255 mapped to `ISimpleAudioVolume` or linear sample scaling), `SetPan`, `GetOutputTime`, `GetWrittenTime`, and `IsPlaying`.
   - Guarantee full `IAudioClient::Stop()` + `Release()` teardown when closing or transitioning to DSD.

3. **DSD Host Controller & Same-DAC Contention Guard (`src/plugin/dsd_host_controller.hpp/.cpp`):**
   - Manage the per-PID Windows Named Pipe (`\\.\pipe\mm_asio_dsd_bridge_<pid>`) and child process handle (`CreateProcessW` with `CREATE_NO_WINDOW`).
   - Choose `asio-bridge-host64.exe` if the active `CLSID` is registered in `HKLM\SOFTWARE\ASIO`, else `asio-bridge-host32.exe`. Pass active `log_level` to the host.
   - Enforce exact teardown sequencing:
     - PCM -> DSF: close WASAPI sink completely, sleep `config.settle_ms`, spawn host, send `open` + `play`.
     - DSF -> PCM: send `stop`, wait up to `2000 ms` on child process handle (`WaitForSingleObject`) for clean ASIO unload, then open WASAPI.
   - Track-path handoff and routing (`src/plugin/track_router.hpp/.cpp`): implement `docs/asio_dop_spec.md` Section 5.1 as a pure `TrackRouter` class with an injected clock and no Win32, WASAPI or pipe dependencies. It owns the `latest` / `session` / `addon_connected` state, returns the routing decision and `route_source` for `Open()`, and classifies each later notification as absorbed, late correction, or next-track. The controller owns the mutex + condition variable and performs the in-place re-route (PCM -> DSD and DSD -> PCM) that a late correction requires. Log the notification-to-`Open()` delta on every `Open()`, `Warn` on `"predicted"` / `"none"`, and `Info` on corrections.
   - Smooth hardware clock reporting: poll `status` periodically (every 100 ms on a background thread) and interpolate `GetOutputTime()` with `QueryPerformanceCounter` so MediaMonkey's UI thread never blocks on pipe I/O.
   - Live DAC switching (`SwitchDriver(new_clsid)`): update `asio-bridge.json`; if a `.dsf` is currently playing, snapshot `position_ms` + `paused` state, stop & wait for current host process exit, respawn host targeting `new_clsid`, send `open` + `seek(position_ms)` + `play`/`pause`.

4. **Loopback HTTP Control Server (`src/plugin/http_control_server.hpp/.cpp`):**
   - Lightweight Winsock2 (`ws2_32`) HTTP/1.1 server bound strictly to `127.0.0.1:0` (ephemeral port).
   - On `Init()`, generate a 32-byte random hex token via `BCryptGenRandom` and atomically write `%LOCALAPPDATA%\mm-asio-dsd-bridge\session.json` (`port`, `token`, `pid`). Delete `session.json` on `Quit()`.
   - Enforce `X-Bridge-Token` header on all endpoints (`401` on mismatch) and handle `OPTIONS` CORS preflight cleanly for MediaMonkey's Chromium engine. Never log the token value.
   - Implement all endpoints per `docs/asio_dop_spec.md` Section 6.2:
     - `POST /v1/track` (`path` plus optional `next_path`)
     - `GET /v1/state` (including `log_level`, `addon_connected`, and `route_source`)
     - `POST /v1/driver`
     - `POST /v1/control-panel`
     - `POST /v1/log` (writes JS addon diagnostic messages to `plugin.log` with `[addon]` component tag after redacting any accidental token substring)
     - `POST /v1/open-logs` (ensures logs folder exists and opens `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\` via `ShellExecuteW`)

5. **UX Surface #2 — Win32 `Config()` Dialog (`src/plugin/config_dialog.hpp/.cpp`, `src/plugin/resource.rc`):**
   - Native Win32 modal dialog opened when the user clicks **Configure** in MediaMonkey's Output Plug-ins panel:
     - Active ASIO Driver dropdown (populated from `asio_registry`, displaying `"<Description> (64-bit)"` / `"(32-bit)"`).
     - Per-DAC profile controls (dynamically refreshed when changing the dropdown):
       - DSD Transport Mode (`Auto (Native DSD -> DoP)`, `Force DoP`)
       - Bit Order (`Auto`, `LSB1`, `MSB1`)
       - Relay-Pop Silence Lead-In (`0..1000` ms)
     - Non-DSF Fallback & Diagnostics controls:
       - WASAPI Mode (`Shared`, `Exclusive`)
       - Same-DAC Transition Settle Delay (`0..500` ms)
       - **Log Level** dropdown (`Error`, `Warn`, `Info`, `Debug`, `Trace` — notes that `Debug`/`Trace` mirrors to DebugView)
       - Read-only addon status line: `Addon: connected` or `Addon: not connected (.dsf routing disabled)`, from `addon_connected`.
     - Buttons: **Probe Driver** (runs `asio-bridge-host --probe <CLSID>` with 3s timeout and shows live capability text), **ASIO Control Panel** (runs `--control-panel <CLSID>`), **Open Logs Folder** (opens `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\`), **OK** (saves `asio-bridge.json`, updates live `Logger::SetLevel()`, and triggers `SwitchDriver` if active `CLSID` changed), **Cancel**.

6. **Automated Tests (`tests/test_plugin_x86.cpp`):**
   - Verify `out_asio_bridge.dll` loads via `LoadLibraryW` in an x86 test harness, exports `winampGetOutModule`, returns `OUT_VER`, starts the loopback HTTP server, rejects unauthenticated requests with `401`, accepts `POST /v1/track`, `GET /v1/state`, and `POST /v1/log` with valid token, writes expected entries to `plugin.log`, and confirms the bearer token never appears in `plugin.log`.
   - `TrackRouter` sequences with a fake clock (`tests/test_track_router.cpp`): notification before `Open()`; notification inside the wait; timeout routed by `next_path`; timeout routed by the repeated `path` when `next_path` is absent; no wait and PCM when the addon never connected; duplicate `play` notification absorbed; late notification that confirms a prediction; late notification that corrects PCM -> DSD and DSD -> PCM; a contradicting notification after `kLateCorrectionMs` or after a `"notified"` `Open()` held for the next `Open()` without interrupting the session; and `.DSF` matched case-insensitively.

### Verification Gate
**Dev gate (dev machine):**
- Build `x86-release` cleanly at `/W4` and pass all x86 Catch2 tests (`ctest --preset x86-release --output-on-failure`).
- Confirm `dumpbin /EXPORTS` on `out_asio_bridge.dll` exports exact undecorated `winampGetOutModule`.

**Field gate (test computer):** none for this sprint. The plugin is first exercised in MediaMonkey in Sprint 3 and qualified in Sprint 4.
