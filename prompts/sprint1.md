# Sprint 1 — Out-of-Process ASIO DSD Host, Direct DSF Reader & DoP v1.1 Packer

Implement Sprint 1 (`src/host/`): the out-of-process DSD-only ASIO playback host (`asio-bridge-host64.exe` and `asio-bridge-host32.exe`) with direct `.dsf` streaming, Native ASIO DSD (`LSB1`/`MSB1`), DoP v1.1 fallback, `--probe <CLSID>` diagnostics, `--control-panel <CLSID>` launch mode, and real-time-safe `host.log` + DebugView instrumentation.

Follow `@docs/asio_dop_spec.md` Sections 2, 3, 4, 6.1, and 8 strictly.

### Technical Requirements
1. **Direct `.dsf` Reader (`src/host/dsf_reader.hpp/.cpp`):**
   - Open `.dsf` strictly read-only (`GENERIC_READ`, `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE`).
   - Parse and validate the 92-byte Sony DSF v1.01 header (`DSD `, `fmt `, `data`), supporting DSD64 (`2822400`), DSD128 (`5644800`), DSD256 (`11289600`), and DSD512 (`22579200`), `bits_per_sample` `1` or `8`, and arbitrary `block_size_per_channel` (default `4096`).
   - Expose planar per-channel reads (`ReadChannelBytes(channels_out, bytes_per_ch)`) backed by a double-buffered prefetch worker thread so the real-time ASIO `bufferSwitch` callback **never** performs disk I/O or heap allocations.
   - Implement millisecond seeking (`SeekMs(uint32_t time_ms)`) aligned to 16-sample (2-byte/ch) boundaries so DoP frame alignment stays exact.
   - Pad past `sample_count / 8` with DSD silence (`0x69`) and track exact EOF + hardware drain completion.

2. **DSD & DoP Buffer Packers (`src/host/dsd_packer.hpp/.cpp` — pure testable module, zero ASIO COM dependency):**
   - **Native DSD Packer:** fills per-channel ASIO buffers (`bufferSize / 8` bytes per channel) for `ASIOSTDSDInt8LSB1` and `ASIOSTDSDInt8MSB1`, applying `kBitRev` whenever source `.dsf` bit order differs from driver sample type.
   - **DoP v1.1 Packer:**
     - Computes carrier rate (`dsd_rate / 16`).
     - Packs alternating `0x05` / `0xFA` markers across all channels synchronously on every PCM frame.
     - **CRITICAL:** Reverses `.dsf` `bits_per_sample == 1` bytes via `kBitRev` so the oldest DSD sample sits in bit 15 (MSB of the 16-bit payload) per `docs/asio_dop_spec.md` Section 4.2.
     - Supports `ASIOSTInt32LSB` (24-bit DoP in bits `31..8`, `0x00` in bits `7..0`), `ASIOSTInt24LSB`, `ASIOSTInt32MSB`, and `ASIOSTInt24MSB`.
   - **Silence Generator:** generates `silence_ms` of valid DSD silence (`0x69` raw for Native DSD; `0x69, 0x69` with alternating `0x05`/`0xFA` markers for DoP) for click-free lead-in and lead-out.

3. **ASIO Engine (`src/host/asio_engine.hpp/.cpp`):**
   - Run on a dedicated COM STA thread with a hidden `HWND_MESSAGE` window.
   - Instantiate driver via `CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, &driver)`. The engine obtains its `IASIO*` through an injectable factory whose production implementation is this `CoCreateInstance` call, so unit tests can supply a scripted fake driver (`docs/asio_dop_spec.md` Section 9).
   - Implement transport negotiation per `DriverProfile`:
     - `Auto`: test `kAsioCanDoIoFormat(kASIODSDFormat)` + `kAsioSetIoFormat(kASIODSDFormat)` + `canSampleRate(dsd_rate)` -> re-query `getChannelInfo()` for `LSB1`/`MSB1`; on failure, revert to `kASIOPCMFormat` and negotiate DoP carrier rate (`dsd_rate / 16`) + 24/32-bit PCM sample type.
     - `ForceDoP`: negotiate `kASIOPCMFormat` + DoP carrier rate directly.
     - Honor explicit `bit_order` override (`LSB1`/`MSB1`) if configured.
   - Track real-time hardware position and diagnostics via lock-free atomics updated in `bufferSwitch` / `bufferSwitchTimeInfo` (`callbacks_served`, `buffer_underruns`, `silence_frames_emitted`, sample counter + seek base offset). **NEVER** call the logger inside `bufferSwitch`.
   - On `Stop()` / `Pause()`: switch lock-free state to drain `silence_ms` of DSD silence, then call `ASIOStop()`, `ASIODisposeBuffers()`, and `driver->Release()`.

4. **Host Logging & CLI Modes (`src/host/main.cpp`):**
   - Initialize `Logger` to `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\host.log` using `config.log_level` (overridable via `--log-level <level>` or the `open` pipe command).
   - Log all key diagnostic milestones on control/prefetch threads: `.dsf` header fields (`rate`, `channels`, `bits_per_sample`, `sample_count`, `block_size`), `CoCreateInstance` `HRESULT`, `kAsioCanDoIoFormat`/`kAsioSetIoFormat` return codes, `ASIOGetChannelInfo` sample type, Native DSD vs DoP fallback reason, seek target byte/block math, periodic 1-second atomic callback/underrun summaries (at `Debug`/`Trace`), and final session summary on stop (at `Info`).
   - `--pipe <pipe_name>`: connect to `out_asio_bridge.dll`'s named pipe and execute the JSON command loop (`open`, `play`, `pause`, `seek`, `stop`, `status`). Exit cleanly with code `0` upon `stop` or pipe disconnect (guaranteed ASIO driver release). The pipe disconnect path is load-bearing: MediaMonkey's playing process can end without calling `Close()` or `Quit()` (`docs/mm_host_behavior.md`), so a closed pipe must stop the stream, release the driver and exit, and a test must cover it.
   - `--probe <CLSID>`: instantiate driver, probe `kAsioCanDoIoFormat(kASIODSDFormat)`, supported DSD rates (`64/128/256/512`), DSD sample type (`LSB1`/`MSB1`), supported DoP PCM carrier rates (`176.4/352.8/705.6/1411.2 kHz`) + PCM sample type, print a single clean JSON report to stdout, release driver, and exit. Handle offline/unplugged DAC errors gracefully with structured JSON (`"online":false`).
   - `--list-drivers`: print JSON array of all discovered x64 and x86 ASIO drivers from Windows Registry.
   - `--control-panel <CLSID>`: instantiate driver, call `ASIOControlPanel()`, pump message loop until control panel window closes, then release cleanly.

5. **Unit Tests (`tests/test_dsd_packer.cpp`, `tests/test_dsf_reader.cpp`):**
   - Verify Native DSD `LSB1` vs `MSB1` packing for both `bits_per_sample = 1` and `bits_per_sample = 8` inputs.
   - Verify DoP v1.1 `ASIOSTInt32LSB` and `ASIOSTInt24LSB` output byte-for-byte: alternating `0x05`/`0xFA` markers across consecutive frames and channels, exact bit-reversal placing oldest `.dsf` bit 0 into DoP bit 15, and valid DoP silence frames (`0x69 0x69` with intact markers).
   - Verify `DsfReader` arbitrary seeks across 4,096-byte block boundaries and `0x69` tail padding on a synthetic multi-block `.dsf` fixture.
   - `tests/test_asio_engine.cpp` with `tests/fake_asio_driver.hpp` (a test-only `IASIO` implementation that drives `bufferSwitch` from its own thread and captures the output buffers; never linked into a shipped binary). Cover: native DSD accepted as `LSB1` and as `MSB1`; DSD rejected at `kAsioCanDoIoFormat`, at `kAsioSetIoFormat`, and at `canSampleRate`, each falling back to DoP; `ForceDoP`; explicit `bit_order` override; exact lead-in and lead-out silence length for `silence_ms`; position and underrun atomics; EOF followed by drain; and driver release on every exit path.

### Verification Gate
**Dev gate (dev machine):**
- Build and run `ctest` for BOTH `x64-release` and `x86-release`.
- Run `asio-bridge-host64.exe --list-drivers` and `--probe {232685C6-6548-49D8-846D-4141A3EF7560}` (ASIO4ALL v2, the only driver on the dev machine), and the same two commands with `asio-bridge-host32.exe`. Expect valid JSON, exit code `0`, native DSD reported as unsupported, and no stream started.

**Field gate (test computer):**
- Add both host executables to the field kit manifest. Provide exact CLI commands to run `asio-bridge-host64.exe --list-drivers` and `asio-bridge-host64.exe --probe <CLSID>` against the real installed USB DAC drivers, and save each JSON report to `docs/field_results/`.

**Result (2026-12-07):** recorded in `docs/field_results/sprint1_host_probe.md`. The iFi USB Audio Device reports native DSD `DSDInt8MSB1` at DSD64 through DSD512, and DoP `Int32LSB` through DSD256.
