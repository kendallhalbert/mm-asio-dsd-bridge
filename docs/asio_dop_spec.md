# MediaMonkey DSD-Only ASIO Bridge — Technical & Binary Specification

Authoritative reference for `mm-asio-dsd-bridge` Sprints 0–5.

---

## 1. End-to-End Architecture

```text
MediaMonkey 2024 (x86)                                      Out-of-Process Host (x64 or x86)
+--------------------------------------------------+        +------------------------------------------+
| Toolbar Menu & Track Watcher (JS Addon)          |        | asio-bridge-host64.exe (or host32.exe)   |
|   - init.js / actions_add.js                     |        |   - Direct .dsf file reader (read-only)  |
|   - fetch() -> 127.0.0.1:<port> (Bearer token)   |        |   - Native ASIO DSD (LSB1 / MSB1)        |
+------------------------+-------------------------+        |   - DoP v1.1 Packer (0x05 / 0xFA)        |
                         | Loopback HTTP                    |   - ASIO hardware sample-pos clock       |
                         v                                  |   - Rotating logger -> host.log          |
+--------------------------------------------------+        +--------------------+---------------------+
| out_asio_bridge.dll (x86 Winamp Out_Module)      |                             ^
|   - Non-DSF -> Local WASAPI IAudioClient sink    +-----------------------------+ Named Pipe (Control Only)
|   - DSF     -> Discards f_dsd.dll PCM; routes    |                     \\.\pipe\mm_asio_dsd_bridge_<mm_pid>
|                transport/clock to ASIO host      |
|   - Win32 Config() Dialog (per-DAC overrides)    |
|   - Rotating logger -> plugin.log                |
+--------------------------------------------------+
```

---

## 2. Direct `.dsf` Reader Contract (DSD64 / DSD128 / DSD256 / DSD512)

Read `.dsf` files strictly read-only (`GENERIC_READ`, `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE`) so concurrent reads against `sacd-mmvfs` or MediaMonkey's `f_dsd.dll` never block.

### 2.1 Sony DSF v1.01 Header Offsets (Little-Endian)
| Offset | Size | Field | Validation Rule |
| :--- | :--- | :--- | :--- |
| `0x00` | `4` | `chunk_id` | `"DSD "` |
| `0x1C` | `4` | `fmt_id` | `"fmt "` |
| `0x28` | `4` | `format_version` | Must be `1` |
| `0x2C` | `4` | `format_id` | Must be `0` (DSD Raw) |
| `0x34` | `4` | `channel_num` | `1` to `6` (stereo is normal; any count is accepted by the reader, and if the DAC has fewer ASIO output channels than the file has, fail cleanly with an explicit error) |
| `0x38` | `4` | `sample_frequency` | `2822400` (DSD64), `5644800` (DSD128), `11289600` (DSD256), `22579200` (DSD512) |
| `0x3C` | `4` | `bits_per_sample` | `1` (LSB-first) or `8` (MSB-first) |
| `0x40` | `8` | `sample_count` | Total 1-bit samples per channel (`valid_bytes_per_ch = sample_count / 8`) |
| `0x48` | `4` | `block_size_per_channel` | Normally `4096` (honor actual header value) |
| `0x50` | `4` | `data_id` | `"data"` |
| `0x54` | `8` | `data_chunk_size` | `12 + AudioBytes` (`data_offset = 0x5C = 92`) |

### 2.2 Seek & Block Layout
DSF payload at offset `92` consists of repeating block groups:
`[Ch0[block_size], Ch1[block_size], ..., Ch(C-1)[block_size]]`.
* Given seek time `time_ms`:
  ```cpp
  uint64_t target_sample = (uint64_t(time_ms) * sample_frequency) / 1000ULL;
  // Align to byte boundary (8 samples = 1 byte) or 16-sample DoP frame boundary
  uint64_t target_byte_per_ch = (target_sample / 16ULL) * 2ULL;
  uint64_t block_group = target_byte_per_ch / block_size_per_channel;
  uint64_t offset_in_block = target_byte_per_ch % block_size_per_channel;
  ```
* Pad any read past `valid_bytes_per_ch` with DSD silence (`0x69` — alternating `01101001`, balanced 50% duty cycle; note `bitrev(0x69) == 0x96`, also balanced 50% DSD silence).

---

## 3. Steinberg ASIO 2.3 DSD & Registry Specification

### 3.1 Driver Discovery & Bitness Routing
* **64-bit ASIO drivers:** `HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\<SubKey>`
  * `Description` (`REG_SZ`): UI display name
  * `CLSID` (`REG_SZ`): COM GUID string `{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}`
* **32-bit ASIO drivers:** `HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\ASIO\<SubKey>`
* Deduplicate by `CLSID`: if a `CLSID` is present in both 64-bit and 32-bit views, prefer 64-bit (`asio-bridge-host64.exe`). Only spawn `asio-bridge-host32.exe` when a `CLSID` is registered solely in `WOW6432Node\ASIO`.

### 3.2 COM Instantiation & Calling Convention
* Initialize COM STA (`CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)`) on the ASIO host thread.
* Steinberg ASIO convention: pass the driver's own `CLSID` as both `rclsid` and `riid`:
  ```cpp
  IASIO* driver = nullptr;
  HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid,
                                reinterpret_cast<void**>(&driver));
  ```
* **x64 note:** Windows x64 uses a single unified calling convention, so `IASIO` calls directly without thunks.
* **x86 note (`asio-bridge-host32.exe`):** Steinberg's `IASIO` methods (beyond `IUnknown`'s `STDMETHODCALLTYPE` methods) use `__thiscall` on MSVC 32-bit. Include Steinberg's official `iasiodrv.h` / `asio.h` (or define `IASIO` with matching MSVC `__thiscall` virtual methods on x86) so vtable dispatch is exact.

### 3.3 Native ASIO DSD Negotiation (`asio.h`)
Key constants from Steinberg ASIO 2.3 SDK:
* `ASE_OK = 0`
* `ASE_SUCCESS = 0x3f4847a0` (required success code for `ASIOFuture` calls!)
* `kASIOFormatInvalid = -1`, `kASIOPCMFormat = 0`, `kASIODSDFormat = 1`
* `ASIOSTDSDInt8LSB1 = 32` (8 DSD samples/byte; oldest sample in LSB bit 0)
* `ASIOSTDSDInt8MSB1 = 33` (8 DSD samples/byte; oldest sample in MSB bit 7)
* `ASIOSTDSDInt8NER8 = 40` (1 sample/byte; uncommon—reject or handle explicitly)

**Initialization Sequence for Native DSD:**
1. `driver->init(hwnd)` (pass a hidden message-only window `HWND_MESSAGE` so vendor control panels and COM pumps behave properly).
2. Probe support:
   ```cpp
   ASIOIoFormat fmt{};
   fmt.FormatType = kASIODSDFormat;
   bool can_dsd = (driver->future(kAsioCanDoIoFormat, &fmt) == ASE_SUCCESS);
   ```
3. Switch driver to DSD mode:
   ```cpp
   ASIOIoFormat req{};
   req.FormatType = kASIODSDFormat;
   ASIOError err = driver->future(kAsioSetIoFormat, &req);
   // Must check err == ASE_SUCCESS
   ```
4. Set DSD sample rate: `driver->canSampleRate(double(sample_frequency))` -> `driver->setSampleRate(double(sample_frequency))`.
5. **Re-query channel info AFTER `kAsioSetIoFormat`:** Call `driver->getChannelInfo(&info)` for output channels `0..C-1` and inspect `info.type`:
   * `ASIOSTDSDInt8LSB1`:
     * Source `.dsf` `bits_per_sample == 1` -> direct `memcpy` (no bit reversal).
     * Source `.dsf` `bits_per_sample == 8` -> reverse bits via `kBitRev[256]`.
   * `ASIOSTDSDInt8MSB1`:
     * Source `.dsf` `bits_per_sample == 1` -> reverse bits via `kBitRev[256]`.
     * Source `.dsf` `bits_per_sample == 8` -> direct `memcpy`.
6. **Buffer size semantics in Native DSD mode:** `ASIOCreateBuffers` `bufferSize` is expressed in **1-bit DSD samples** (always a multiple of 8). Therefore each channel's ASIO buffer holds `bufferSize / 8` **bytes** per `bufferSwitch` callback!

---

## 4. DoP v1.1 (DSD over PCM) Fallback Specification

Used when `dsd_mode == ForceDoP`, or when `dsd_mode == Auto` and Native ASIO DSD is rejected (`can_dsd == false` or `canSampleRate(dsd_rate)` fails).

### 4.1 Carrier Rates
| DSD Rate | DSD Clock | DoP PCM Carrier Rate |
| :--- | :--- | :--- |
| DSD64 | `2,822,400` Hz | `176,400` Hz |
| DSD128 | `5,644,800` Hz | `352,800` Hz |
| DSD256 | `11,289,600` Hz | `705,600` Hz |
| DSD512 | `22,579,200` Hz | `1,411,200` Hz |

### 4.2 Frame & Bit Packing (CRITICAL)
Each DoP PCM sample carries **2 bytes (16 bits)** of DSD audio per channel plus an alternating 8-bit marker (`0x05`, `0xFA`, `0x05`, `0xFA`, ...):
* **Bit ordering in DoP v1.1:**
  * Bits `23..16`: Marker byte (`0x05` on even PCM frames, `0xFA` on odd PCM frames—must toggle identically across all channels on every PCM frame).
  * Bits `15..8`: **Older** 8 DSD samples, with the **oldest** DSD sample in **bit 15 (MSB)**.
  * Bits `7..0`: **Newer** 8 DSD samples, with the **newest** DSD sample in **bit 0 (LSB)**.
* Because `.dsf` (`bits_per_sample == 1`) stores the oldest sample in **bit 0 (LSB)**, each pair of consecutive `.dsf` bytes `(b0, b1)` MUST be bit-reversed before packing:
  ```cpp
  uint8_t hi = (dsf_bits_per_sample == 1) ? kBitRev[b0] : b0; // older 8 DSD bits (MSB-first)
  uint8_t lo = (dsf_bits_per_sample == 1) ? kBitRev[b1] : b1; // newer 8 DSD bits (MSB-first)
  uint8_t marker = (dop_frame_counter & 1) ? 0xFA : 0x05;
  ```
* **ASIO PCM Sample Type Packing:**
  * `ASIOSTInt32LSB` (most common on Windows USB DACs): pack 24-bit DoP value in the **upper 24 bits** with `0x00` in bits `7..0`:
    `uint32_t sample = (uint32_t(marker) << 24) | (uint32_t(hi) << 16) | (uint32_t(lo) << 8);`
  * `ASIOSTInt24LSB` (3 bytes, little-endian): `out[0] = lo; out[1] = hi; out[2] = marker;`
  * `ASIOSTInt32MSB` / `ASIOSTInt24MSB`: big-endian equivalents.
* **DoP Silence Lead-In / Lead-Out:** Emit valid DoP frames with `hi = 0x69, lo = 0x69` (and alternating `0x05`/`0xFA` markers!) for `silence_ms` before the first audio frame and before `ASIOStop()` so the DAC locks into DSD mode cleanly (requires >= 32 consecutive marker frames per DoP v1.1) with zero relay pops.

---

## 5. Winamp `Out_Module` Contract (`out_asio_bridge.dll`, x86)

Export C symbol `Out_Module* winampGetOutModule(void)` (`__declspec(dllexport)`) with `version = OUT_VER` (`0x10`).

**Bitness:** MediaMonkey for Windows ships only as a 32-bit process (the test computer runs 2024.2.2.3223), so `out_asio_bridge.dll` is built for x86 only. The process that loads output plugins is `MediaMonkeyEngine.exe` (in `C:\Program Files (x86)\MediaMonkey 5\` on the test computer), not `MediaMonkey.exe`. The installer rejects an installation whose `MediaMonkeyEngine.exe` (or `MediaMonkey.exe`, when the engine executable is absent) has a PE machine type other than `IMAGE_FILE_MACHINE_I386`, with an explicit message, instead of installing a plugin that cannot load.

**Measured host behaviour:** `docs/mm_host_behavior.md` records how MediaMonkey 2024.2.2.3223 drives an output plugin. The points the plugin depends on:
* `Close()` and then `Open()` are called at every track boundary, also when the same track restarts.
* `Open`, `Write`, `CanWrite`, `Flush`, `IsPlaying` and `Close` run on a playback thread that is new for each `Open()`. `Pause` arrives on a thread of its own and `GetOutputTime` is polled from another, so every entry point is thread-safe and `GetOutputTime` never blocks.
* `IsPlaying()` is polled only after the last `Write` of a track, and `Close()` follows the moment it returns 0.
* `Init()` also runs in short-lived `MediaMonkeyEngine.exe` processes that never play, and the process that plays can end without calling `Quit()`.

### Required Routing Semantics
1. **`Open(int samplerate, int numchannels, int bitspersamp, int bufferlenms, int prebufferms)`:**
   * Resolve the track path per Section 5.1 (fresh notification, bounded wait, then prediction). Save the `Open()` format so a late correction can open WASAPI later.
   * If track path ends with `.dsf` (case-insensitive):
     * Enter **DSD Mode**: tear down WASAPI if open + wait `settle_ms` -> spawn `asio-bridge-host` -> send `Open(path, active_driver_clsid)` -> return prebuffer latency in ms (or `-1` on fatal error).
   * Else:
     * Enter **PCM Mode**: if `asio-bridge-host` is running, send `Stop` and wait for process exit -> initialize WASAPI `IAudioClient` (`Shared` or `Exclusive`) on the render endpoint chosen by `wasapi_device_id` (Section 5.2) -> return latency in ms.
2. **`Write(char* buf, int len)` & `CanWrite()`:**
   * **PCM Mode:** write to WASAPI ring buffer normally.
   * **DSD Mode:** discard `buf` (`f_dsd.dll`'s decimated PCM). Pace `CanWrite()` against `asio-bridge-host`'s real hardware playback position so `f_dsd.dll` neither stalls nor runs far ahead of real time.
3. **`Flush(int t)` (Seek):**
   * **DSD Mode:** forward `Seek(t)` (milliseconds) to `asio-bridge-host`; reset local pacing clock to `t`.
4. **`Pause(int pause)`:**
   * **DSD Mode:** forward `Pause(pause != 0)` to `asio-bridge-host` (host emits brief DSD silence and calls `ASIOStop()` / `ASIOStart()`).
5. **`GetOutputTime()` & `GetWrittenTime()` & `IsPlaying()`:**
   * **DSD Mode:** return live hardware elapsed milliseconds from `asio-bridge-host` (cached/interpolated via `QueryPerformanceCounter` between pipe updates so MediaMonkey's UI stays silky smooth without blocking the UI thread). Return `IsPlaying() == 0` once `asio-bridge-host` signals EOF + drain complete so MediaMonkey advances to the next track cleanly.
6. **`Close()`:**
   * **DSD Mode:** send `Stop` to `asio-bridge-host` and wait up to `2000 ms` for clean exit (force-terminate only on hang).
7. **`Config(HWND hwndParent)`:**
   * Open the modal Win32 configuration dialog (UX Surface #2) reading/writing `asio-bridge.json`, exposing **PCM Output Device** (Section 5.2), **Log Level** and **Open Logs Folder**, and offering an **ASIO Control Panel** button (delegated to `asio-bridge-host --control-panel <CLSID>`).

### 5.1 Track-Path Handoff & Routing Decision

`Out_Module` carries no file path, so routing depends on the JS addon's `POST /v1/track`. MediaMonkey delivers player events to the addon asynchronously, so a notification can arrive after `Open()`. The plugin decides at `Open()` and corrects once if a late notification contradicts that decision. The addon sends the current path and the expected next path on the `trackChanged` and `play` states of the player's `playbackState` event, so a lost or late notification is covered by the following one. It sends again on `listReordered`, which keeps `next_path` current when shuffle changes the order.

Measured on the test computer (`docs/mm_host_behavior.md`): `trackChanged` is raised for every change of track and never when the same track starts again; it reaches the addon between 40 ms before and 28 ms after `Open()`. `play` follows every `Open()` by 2 to 34 ms. No notification for the next track arrives before the current track's `Close()`.

**State:**
* `latest`: the last notification (`path`, optional `next_path`, arrival time, `consumed` flag).
* `session`: the path and mode routed by the current `Open()`, its `route_source`, and the `Open()` time and format.
* `previous_drained`: true when the last session played to its end, that is, the plugin returned `IsPlaying() == 0` before `Close()`. False for the first `Open()` of the process and after a session closed early (skip, restart, stop).
* `addon_connected`: true once any authenticated HTTP request has arrived in this process.

**At `Open()`, first match wins (then mark `latest` consumed):**
1. `latest` is unconsumed -> route by `latest.path`; `route_source = "notified"`.
2. `addon_connected` -> wait up to `kHandoffWaitMs` (`250 ms`) on the condition variable; if a notification arrives, apply rule 1. Never wait when `addon_connected` is false.
3. `latest` exists -> predict; `route_source = "predicted"`:
   * `previous_drained` is true -> `latest.next_path` if present, else `latest.path`. MediaMonkey advanced on its own, and `next_path` was right for sequential, shuffle and repeat order in every measured case.
   * `previous_drained` is false -> `latest.path`. Every change of track produces a `trackChanged`, so silence from the addon means the same track is starting again.
4. No notification has ever arrived -> PCM Mode; `route_source = "none"`.

**A notification arriving while a session is open:**
1. `path` equals `session.path` -> mark consumed and keep its `next_path`; set `route_source = "notified"`. No other effect.
2. `path` differs and it arrives within `kLateCorrectionMs` (`2000 ms`) of `Open()` -> it belongs to this `Open()`, whatever the `route_source`. (A `"notified"` route can be wrong too: a notification that arrived after its own session closed is consumed by the next `Open()`.) Mark consumed, set `session.path`, and if the routed mode is wrong, re-route in place once (`route_source = "corrected"`):
   * PCM -> DSD: WASAPI `Stop()` + `Release()`, sleep `settle_ms`, spawn host, `open` + `seek(elapsed_ms)` + `play`.
   * DSD -> PCM: `stop` the host and wait for exit, then open WASAPI with the saved `Open()` format. PCM discarded before the correction is not replayed.
3. Otherwise -> it announces the next track. Leave it unconsumed for the next `Open()`; never interrupt the current session.

**Visibility (no silent PCM fallback):**
* `GET /v1/state` reports `addon_connected` and `route_source`. When `route_source` is `"none"` the status string is `"WASAPI PCM (track path unknown)"`.
* Log `Warn` for every `Open()` routed as `"predicted"` or `"none"` (with the wait that elapsed) and `Info` for every correction.
* The `Config()` dialog shows whether the addon is connected, and states that `.dsf` routing is disabled while it is not.

`kHandoffWaitMs` and `kLateCorrectionMs` are compile-time constants. The Section 9.1 probe confirmed both: the latest notification arrived 34 ms after `Open()`. The probe's `Open()` returned at once, so it could not show whether `play` reaches the addon while the real `Open()` is still waiting; the rules above are correct either way, and the Sprint 3 field gate records which it is. The decision logic lives in a pure class with an injected clock so every sequence above is unit-tested.

### 5.2 PCM Output Device

PCM tracks play through the plugin's WASAPI sink, which has no connection to the ASIO driver. Which render endpoint it uses is a separate setting, so PCM can play on the same DAC as DSD, or anywhere else.

* `wasapi_device_id` (Section 7) is an `IMMDevice::GetId()` endpoint ID, stored as UTF-8. Empty means the Windows default playback device (`eConsole`, `eRender`). It is a single global setting, not part of the per-driver profile: the user picks the PCM device once, and switching ASIO drivers does not change it.
* The ID is resolved on every PCM `Open()` (`IMMDeviceEnumerator::GetDevice`), so a change takes effect at the next track and never interrupts a track that is playing. Only endpoints in the `DEVICE_STATE_ACTIVE` state are offered for selection.
* A configured device that is unplugged, disabled, or no longer exists is not an error and is not silently forgotten: the plugin opens the Windows default device for that track, logs `Warn` once per `Open()` naming the stored ID, and keeps the stored ID so the choice returns when the device does.
* A DAC usually exposes two things: an ASIO driver and a Windows playback endpoint (often named after the same product). The dropdown shows the endpoint's friendly name and, when it is the Windows default, a `(Windows default)` suffix. The plugin does not try to guess which endpoint belongs to which ASIO driver.
* Exclusive mode on the chosen device behaves as in Section 5. The same-DAC contention guard is unchanged: PCM -> DSF still releases WASAPI completely before the host starts.

---

## 6. Dual-Protocol IPC Contracts

### 6.1 Named Pipe: `out_asio_bridge.dll` <-> `asio-bridge-host`
* Pipe name: `\\.\pipe\mm_asio_dsd_bridge_<mm_pid>` (created by `out_asio_bridge.dll` with current-user DACL).
* Framing: length-prefixed UTF-8 JSON (`uint32_t le_len` + JSON bytes).
* Commands (`DLL -> Host`):
  * `{"cmd":"open","path":"S:\\Album\\01.dsf","clsid":"{...}","profile":{...},"log_level":"Info"}`
  * `{"cmd":"play"}`
  * `{"cmd":"pause","paused":true}`
  * `{"cmd":"seek","time_ms":42500}`
  * `{"cmd":"stop"}`
  * `{"cmd":"status"}`
* Responses (`Host -> DLL`):
  * `{"ok":true,"mode":"DSD64 Native (LSB1)","position_ms":42510,"duration_ms":241000,"playing":true,"eof":false,"error":""}`

### 6.2 Loopback HTTP: MediaMonkey JS Addon <-> `out_asio_bridge.dll`
* Bind strictly to `127.0.0.1` on port `0` (OS-assigned ephemeral port).
* On DLL `Init()`, generate a 32-byte CSPRNG hex token (`BCryptGenRandom`) and write `%LOCALAPPDATA%\mm-asio-dsd-bridge\session.json`:
  ```json
  { "port": 54321, "token": "<64-hex-chars>", "pid": 12345 }
  ```
* `Quit()` deletes `session.json` only if its `pid` is still this process. MediaMonkey does not always call `Quit()`, so a stale file is expected and must be harmless: the addon re-reads it whenever a request fails.
* Every HTTP request MUST include header `X-Bridge-Token: <token>` (reject missing/wrong token with `401 Unauthorized`). Include `Access-Control-Allow-Origin` only as needed for MediaMonkey's Chromium origin (`file://` / `app://`).
* Endpoints:
  * `POST /v1/track` — body `{"path":"S:\\Album\\01.dsf","next_path":"S:\\Album\\02.dsf"}` (`path` is MediaMonkey's current track; `next_path` is optional and omitted when MediaMonkey reports no next track; feeds the Section 5.1 routing state and signals the `Open()` condition variable).
  * `GET /v1/state` — returns active `clsid`, `log_level`, list of discovered ASIO drivers (`clsid`, `description`, `bitness`), `wasapi_device_id` (as stored) with `wasapi_devices` (active render endpoints: `id`, `name`, `is_default`), `wasapi_device_available` (false when the stored ID is not among them), `addon_connected`, `route_source` (`"notified"`, `"predicted"`, `"corrected"`, `"none"`), and live playback status string (e.g., `"DSD64 Native"`, `"DSD64 DoP"`, `"WASAPI PCM"`, `"WASAPI PCM (track path unknown)"`, `"Idle"`).
  * `POST /v1/driver` — body `{"clsid":"{...}"}` (updates `asio-bridge.json`; if a `.dsf` track is currently playing, performs crash-safe host respawn at current `position_ms`).
  * `POST /v1/wasapi-device` — body `{"id":"{0.0.0.00000000}.{...}"}` (`""` selects the Windows default device). Updates `asio-bridge.json`; takes effect at the next PCM `Open()` (Section 5.2). Rejects an ID that is not valid per Section 7 with `400`; an ID that is valid but not currently present is accepted.
  * `POST /v1/control-panel` — spawns `asio-bridge-host --control-panel <active_clsid>`.
  * `POST /v1/log` — body `{"level":"Info","msg":"..."}` (appends JS addon diagnostic message into `plugin.log` tagged `[addon]`, honoring `config.log_level` and stripping/redacting any accidental token substrings).
  * `POST /v1/open-logs` — ensures `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\` exists and opens it in Windows Explorer (`ShellExecuteW(..., L"explore", ...)`).

### 6.3 Host Command Line (`asio-bridge-host64.exe` / `asio-bridge-host32.exe`)
* `--pipe <full pipe name>`: connect to the plugin's pipe (retrying for up to 5 s) and serve Section 6.1. A `stop` command, or the pipe closing for any reason, stops the stream, releases the driver and exits with code `0`. Closing the pipe is the normal result of the plugin's process ending without `Close()` or `Quit()`.
* `--list-drivers`: prints a JSON array of `{"clsid","description","has_x64","has_x86","host_bitness"}` read from both registry views and exits `0`.
* `--probe <CLSID>`: loads the driver, asks what it supports, prints one JSON document and exits `0` (`2` when the driver could not be probed; the JSON then has `"ok": false` and an `error`). It never creates buffers or starts a stream. Fields: `ok`, `online` (the driver loaded and `init()` succeeded), `error`, `clsid`, `driver{name,version}`, `input_channels`, `output_channels`, `buffer{min,max,preferred,granularity}`, `pcm_sample_type`, `native_dsd{supported,sample_type}`, and `rates` keyed `DSD64`..`DSD512`, each `{dsd_hz,dop_carrier_hz,native,dop}`.
* `--control-panel <CLSID>`: shows the driver's own control panel and exits when its window closes.
* `--log-level <level>` and `--log-file <path>` override the log level and the default `host.log` location. Usage errors exit `64`. stdout carries JSON only.

---

## 7. Shared Configuration Schema (`asio-bridge.json`)

Location: `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` (world-readable, authenticated-users writable ACL provisioned by the WiX installer so non-elevated MediaMonkey sessions can switch DACs and save settings).

```json
{
  "schema_version": 1,
  "active_driver_clsid": "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}",
  "wasapi_mode": "Shared",
  "wasapi_device_id": "",
  "settle_ms": 50,
  "log_level": "Info",
  "drivers": {
    "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}": {
      "dsd_mode": "Auto",
      "bit_order": "Auto",
      "silence_ms": 100
    }
  }
}
```
* `wasapi_mode`: `"Shared"` | `"Exclusive"`
* `wasapi_device_id`: WASAPI render endpoint ID (Section 5.2), `""` = Windows default playback device (default `""`). At most 200 bytes, no control characters; the field may be absent. Keyed by endpoint ID, never by display name or list index.
* `log_level`: `"Error"` | `"Warn"` | `"Info"` | `"Debug"` | `"Trace"` (default `"Info"`)
* `dsd_mode`: `"Auto"` | `"ForceDoP"`
* `bit_order`: `"Auto"` | `"LSB1"` | `"MSB1"`
* `silence_ms`: integer `0..1000` (default `100`)
* `settle_ms`: integer `0..500` (default `50`)

---

## 8. Structured Rotating Logging & DebugView Correlation

### 8.1 Log Files & Rotation Policy
* Directory: `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\` (per-user writable without elevation; zero cross-process file lock contention). On true uninstall (`REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE`) it is removed from the uninstalling user's profile by a custom action that impersonates that user. Other users' profiles are not touched.
* Files:
  * `plugin.log` — written by `out_asio_bridge.dll` (including JS addon messages forwarded via `POST /v1/log`).
  * `host.log` — written by `asio-bridge-host64.exe` / `asio-bridge-host32.exe`.
* Format: `YYYY-MM-DDTHH:MM:SS.mmmZ [LEVEL] [pid:tid] [component] message`
* Rotation: roll over when file size exceeds **5 MB** (`5 * 1024 * 1024` bytes), shifting `.log.2 -> .log.3`, `.log.1 -> .log.2`, `.log -> .log.1` (max **3 archives** kept per file; ~30 MB cap total).

### 8.2 Real-Time Audio Safety (ASIO Callback Rule)
* Never write to disk, allocate heap memory, or acquire the logger mutex inside `bufferSwitch` or `bufferSwitchTimeInfo`.
* Maintain lock-free `std::atomic<uint64_t>` counters (`callbacks_served`, `buffer_underruns`, `silence_frames_emitted`, `last_position_ms`) and emit a compact summary line from the control/prefetch thread once per second (at `Debug`/`Trace`) and once on `Stop` (at `Info`).

### 8.3 Sysinternals DebugView Mirror (`OutputDebugStringW`)
* Whenever `log_level` is `Debug` or `Trace`, mirror every emitted line to `OutputDebugStringW` prefixed with `[MM-ASIO-BRIDGE] ` and terminated with `\n`.
* Keep individual mirrored lines under 1,024 characters (Win32's internal `DBWIN_BUFFER` is 4 KB total).
* Running Sysinternals DebugView (with *Capture -> Capture Win32* enabled, launched before MediaMonkey) or `dbgviewcli --no-banner --duration 30` alongside MediaMonkey's Debug build interleaves MediaMonkey's internal events, `out_asio_bridge.dll`, and `asio-bridge-host` chronologically in one stream.

### 8.4 Redaction Rule
* Never emit `X-Bridge-Token`, `session.json` token contents, or `Authorization` headers to any log file or `OutputDebugStringW`. Pass HTTP headers through a redaction helper before logging.

---

## 9. Verification Environments & Gates

Development and qualification happen on two machines, so every sprint has two gates.

| | Dev machine | Test computer |
| :--- | :--- | :--- |
| Role | Build, unit tests, packaging | MediaMonkey and DAC qualification |
| MediaMonkey | Not installed | 2024.2.2.3223 (32-bit) |
| ASIO drivers | ASIO4ALL v2 only (PCM wrapper, no native DSD) | The USB DAC drivers under test |

* **Dev gate:** everything an agent can run on the dev machine: configure, build and `ctest` for both presets at `/W4`, plus scripts that need neither MediaMonkey nor a DAC. Host CLI modes that never start a stream (`--list-drivers`, `--probe`) may run against ASIO4ALL. Automated runs on the dev machine never start playback on a real audio device.
* **Field gate:** checks that need MediaMonkey or a DAC. They run on the test computer from the field kit (`tools/field_kit/make_field_kit.ps1` zips the binaries of both presets, the addon, and the field scripts). Each field script writes a timestamped JSON result plus the relevant logs; results are copied back to `docs/field_results/` and committed.
* **Status vocabulary:** a sprint is *dev-complete* when its dev gate passes and *accepted* when its field results are recorded. Never report a field gate as passed without a results file.
* **ASIO engine coverage without hardware:** negotiation, fallback, lead-in/lead-out and callback accounting are tested on the dev gate against a scripted fake `IASIO` that lives in `tests/` and is never linked into a shipped binary. The packers and the engine under test are the production code.
* **Installer tests** run only in a disposable VM or Windows Sandbox (Sandbox is not enabled on the dev machine). They wipe `%ProgramData%\mm-asio-dsd-bridge`, so never run them on the test computer's live profile.

### 9.1 MediaMonkey Host-Behaviour Probe (blocks Sprint 2)

Section 5 depends on MediaMonkey behaviour that is not documented. The Sprint 0 probe (`tools/mm_probe/`) is run on the test computer and the answers are recorded in `docs/mm_host_behavior.md` before Sprint 2 starts:

1. Does MediaMonkey call `Close()` + `Open()` at every track boundary? Cover PCM -> PCM of the same format, PCM <-> DSF, and DSF -> DSF, for natural advance and for manual skip.
2. What is the delay between the addon's `trackChanged` / `play` events and `Open()`, for natural advance, skip, double-click, and stop -> play of the same track?
3. Which `Open()` parameters does `f_dsd.dll` produce for a `.dsf` (DSD64, and DSD128/256 if available)?
4. Which values does `Flush(t)` carry on seek, and what is the call order at pause and at end of track?
5. Does `app.player.getNextTrack()` name the track that actually plays next (sequential, shuffle, repeat)?

**Result (2026-12-05):** answered in `docs/mm_host_behavior.md` from `docs/field_results/probe_merged.log`. MediaMonkey closed and reopened the output at all 18 boundaries observed, so Section 5.1 stands, with the prediction and late-correction rules adjusted to the measurements.

**Decision:** if answer 1 shows the output staying open across a boundary where either track is a `.dsf`, Section 5 routing is not sufficient. Stop and revise the design before Sprint 2; the preferred direction is a host-side `enqueue` command for DSF -> DSF and an addon-forced stop/play for mixed boundaries. Otherwise Section 5.1 stands, and answers 2 and 5 set `kHandoffWaitMs`, `kLateCorrectionMs`, and whether prediction is kept.

### 9.2 Sprint 1 Host Probe

**Result (2026-12-07):** recorded in `docs/field_results/sprint1_host_probe.md` from `list-drivers.json` and `probe-ifi.json`. The iFi USB Audio Device (`{426061F8-AE6F-457B-9CEB-DF937A008053}`) is online. Native DSD is `DSDInt8MSB1` at DSD64 through DSD512, so `Auto` plays it natively and bit-reverses a `bits_per_sample == 1` file. DoP (`Int32LSB`) is accepted through DSD256; the DSD512 carrier (1,411,200 Hz) is refused, so `ForceDoP` cannot play DSD512 on this DAC. Every installed driver prefers the 64-bit host. The FiiO ASIO driver is installed and was not probed.
