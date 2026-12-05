# Sprint 0 — Repo Bootstrap, Dual x64/x86 Build System, Shared Contracts & Rotating Logger

Initialize the `mm-asio-dsd-bridge` repository from scratch with a clean CMake + vcpkg C++20 workspace supporting BOTH `x64` (ASIO host, MSI custom actions) and `x86` (`out_asio_bridge.dll`, optional 32-bit ASIO host) builds, including the shared real-time-safe rotating logger and DebugView mirror.

Refer to `@docs/asio_dop_spec.md` for all schemas, IPC message formats, registry paths, and logging rules.

### Scope & Files to Create
1. Root build files:
   - `vcpkg.json` declaring `nlohmann-json` and `catch2`.
   - `CMakeLists.txt` and `CMakePresets.json` defining four presets: `x64-debug`, `x64-release`, `x86-debug`, `x86-release` using MSVC + Ninja, `/W4` (`/external:W0` for external headers), with `binaryDir` `out/build/<preset>`.
   - `cmake/vcpkg-toolchain.cmake`: adapt the proven toolchain file from `sacd-mmvfs` (`C:\Users\KenHa\source\repos\sacd-mmvfs\cmake\vcpkg-toolchain.cmake`), which locates MSVC, Ninja and Visual Studio's bundled vcpkg through `vswhere` so presets work from a plain shell. That file is x64-only; parameterize it by target architecture (x86 uses `Hostx64\x86\cl.exe`, the x86 Windows SDK lib directories, and the `x86-windows` triplet). The dev machine has none of `cl`, `ninja` or `vcpkg` on `PATH`, so this is required, not optional.
   - Configure CMake conditional targets cleanly by architecture (`CMAKE_SIZEOF_VOID_P`):
     - On `x64`: build `mm_bridge_common`, `asio-bridge-host64.exe`, `mm_asio_bridge_ca.dll` (Sprint 5), and x64 Catch2 tests.
     - On `x86`: build `mm_bridge_common`, `out_asio_bridge.dll`, `asio-bridge-host32.exe`, and x86 Catch2 tests.
   - Locate Steinberg ASIO SDK headers via a `FindAsioSdk.cmake` module (checking `ASIO_SDK_DIR` env var or `third_party/asiosdk/`), and also provide a clean, spec-accurate minimal COM interface header `src/common/asio_defs.hpp` for unit tests and builds when the vendor SDK zip is not checked in (strictly matching `docs/asio_dop_spec.md` Section 3, including x86 `__thiscall` vs x64 calling conventions).
   - `.gitignore` excluding `build/`, `out/`, `testdata/`, `third_party/asiosdk/`, and local `.dsf`/`.msi` artifacts.
2. Directory layout:
   - `docs/` (contains `asio_dop_spec.md`)
   - `src/common/` (config schema, rotating logger, ASIO registry enumerator, IPC message structs, bit-reversal LUT)
   - `src/host/` (`asio-bridge-host64.exe` / `asio-bridge-host32.exe` — DSF reader, ASIO engine, DoP packer)
   - `src/plugin/` (`out_asio_bridge.dll` — Winamp `Out_Module`, WASAPI sink, loopback HTTP server, Win32 `Config()` dialog)
   - `addon/` (MediaMonkey 2024 JS addon `mmAsioDsdBridge`)
   - `installer/` (WiX Toolset v5 MSI + C++ custom action DLL)
   - `tests/` (Catch2 unit tests + PowerShell qualification scripts)
3. Shared common library (`src/common/`):
   - `config.hpp/.cpp`: `BridgeConfig`, `DriverProfile`, and `LogLevel` (`Error`, `Warn`, `Info`, `Debug`, `Trace`, default `Info`) matching `docs/asio_dop_spec.md` Section 7 (`schema_version = 1`), atomic JSON save (`MoveFileExW`), validation (`silence_ms <= 1000`, `settle_ms <= 500`, valid GUID format for `active_driver_clsid`), and `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` path helper.
   - `logger.hpp/.cpp`: Thread-safe rotating logger per `docs/asio_dop_spec.md` Section 8:
     - Writes UTF-8 lines (`YYYY-MM-DDTHH:MM:SS.mmmZ [LEVEL] [pid:tid] [component] msg`) to `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\<filename>` (default `5 MB` max size, `3` rotated archives `.1`..`.3`, configurable max bytes for unit testing).
     - Runtime `SetLevel(LogLevel)` and `GetLogsDirectory()` helper.
     - Mirrors lines prefixed with `[MM-ASIO-BRIDGE] ` (truncated safely under 1,024 chars with trailing `\n`) to `OutputDebugStringW` whenever active level is `Debug` or `Trace`.
     - Provides `RedactSecret(msg, secret)` helper so `X-Bridge-Token` values are never emitted to disk or DebugView.
   - `asio_registry.hpp/.cpp`: Enumerate `HKLM\SOFTWARE\ASIO` (`KEY_WOW64_64KEY`) and `HKLM\SOFTWARE\WOW6432Node\ASIO` (`KEY_WOW64_32KEY`) regardless of caller bitness; deduplicate by `CLSID` recording `has_x64` and `has_x86` flags plus `description`.
   - `ipc_protocol.hpp/.cpp`: Length-prefixed JSON framing helpers over Windows Named Pipes (`WritePipeMessage` / `ReadPipeMessage`) and typed request/response structs per `docs/asio_dop_spec.md` Section 6.1 (including `log_level` in `open`).
   - `bit_reverse.hpp`: `constexpr std::array<uint8_t, 256> kBitRev` lookup table.
4. Unit tests (`tests/test_common.cpp`):
   - Config JSON round-trip (including `log_level`), default profile fallback for unknown `CLSID`, invalid `silence_ms`/`settle_ms`/`log_level`/GUID rejection.
   - Rotating logger tests: verify rollover at a small test byte threshold (e.g., 512 bytes) produces `.log.1`, `.log.2`, `.log.3` and drops older archives, verify `LogLevel` filtering, verify `RedactSecret`, and verify DebugView mirror gating (`Debug`/`Trace` only, testable via an injectable sink hook).
   - Bit-reversal table verification (`0x01 -> 0x80`, `0x69 -> 0x96`, involution `kBitRev[kBitRev[x]] == x` for all 256 bytes).
   - IPC length-prefixed framing round-trip over an anonymous pipe.
   - ASIO registry deduplication unit test (mocked driver entry list verifying x64 preference over x86 for dual-registered `CLSID`s).
5. MediaMonkey host-behaviour probe (`tools/mm_probe/`, see `docs/asio_dop_spec.md` Section 9.1). Diagnostic only; never installed by the MSI:
   - `out_mm_probe.dll` (x86 Winamp `Out_Module`, description `"MM Probe (silent, logs calls)"`): a silent output that accepts `Write()` at real-time rate and derives `GetOutputTime()` / `GetWrittenTime()` from the bytes written and `QueryPerformanceCounter`. It logs every `Out_Module` call with its arguments, return value, thread id and a UTC millisecond timestamp to `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\probe_out.log`.
   - `mmProbe` addon (`info.json`, `init.js`): listens to `app.player` `playbackState` and appends one line per event (`Date.now()`, state, `getCurrentTrack().path`, `getNextTrack()` path or empty) to `probe_addon.log` in the same folder via `app.filesystem.saveTextToFileAsync(file, text, { append: true })`.
   - `merge_probe_logs.ps1`: merges both logs by timestamp into `probe_merged.log`.
   - `README.md`: install and removal steps for the test computer, and the exact playback script that answers the five questions in Section 9.1 (which tracks to queue, what to click, in which order).
6. Field kit (`tools/field_kit/make_field_kit.ps1`, Section 9): zips whatever field artifacts exist so far into `out/field-kit/mm-asio-dsd-bridge-field-kit.zip`, driven by a manifest list that later sprints extend. In this sprint it contains the probe DLL, the `mmProbe` addon, `merge_probe_logs.ps1` and the probe `README.md`. It fails if a listed file is missing.

### Verification Gate
**Dev gate (dev machine):**
- Configure, build, and run tests for BOTH presets:
  - `cmake --preset x64-release && cmake --build --preset x64-release && ctest --preset x64-release --output-on-failure`
  - `cmake --preset x86-release && cmake --build --preset x86-release && ctest --preset x86-release --output-on-failure`
- Zero compiler warnings at `/W4`.
- `out_mm_probe.dll` builds for x86 and `dumpbin /EXPORTS` shows undecorated `winampGetOutModule`.
- `make_field_kit.ps1` produces the zip with every listed file.

**Field gate (test computer, MediaMonkey 2024.2.2.3223):**
- Run the probe per `tools/mm_probe/README.md`, copy `probe_merged.log` to `docs/field_results/`, and record the five answers in `docs/mm_host_behavior.md`. Sprint 2 does not start until this file exists.
