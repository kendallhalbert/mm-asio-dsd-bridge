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
|   - DSF     -> Discards f_dsd.dll PCM; routes    |                               \\.\pipe\mm_asio_dsd_<pid>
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
| `0x34` | `4` | `channel_num` | `2` (stereo) or `5`/`6` (multichannel; if DAC has only 2 ASIO outputs, fail cleanly with explicit error) |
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

### Required Routing Semantics
1. **`Open(int samplerate, int numchannels, int bitspersamp, int bufferlenms, int prebufferms)`:**
   * Check pending track path received from the MM5 JS addon over loopback HTTP (wait up to `120 ms` on a condition variable if `Open()` arrives slightly ahead of `trackChanged`).
   * If track path ends with `.dsf` (case-insensitive):
     * Enter **DSD Mode**: tear down WASAPI if open + wait `settle_ms` -> spawn `asio-bridge-host` -> send `Open(path, active_driver_clsid)` -> return prebuffer latency in ms (or `-1` on fatal error).
   * Else:
     * Enter **PCM Mode**: if `asio-bridge-host` is running, send `Stop` and wait for process exit -> initialize WASAPI `IAudioClient` (`Shared` or `Exclusive`) -> return latency in ms.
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
   * Open the modal Win32 configuration dialog (UX Surface #2) reading/writing `asio-bridge.json`, exposing **Log Level** and **Open Logs Folder**, and offering an **ASIO Control Panel** button (delegated to `asio-bridge-host --control-panel <CLSID>`).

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
* Every HTTP request MUST include header `X-Bridge-Token: <token>` (reject missing/wrong token with `401 Unauthorized`). Include `Access-Control-Allow-Origin` only as needed for MediaMonkey's Chromium origin (`file://` / `app://`).
* Endpoints:
  * `POST /v1/track` — body `{"path":"S:\\Album\\01.dsf"}` (notifies DLL of active/upcoming track path and signals the `Open()` condition variable).
  * `GET /v1/state` — returns active `clsid`, `log_level`, list of discovered ASIO drivers (`clsid`, `description`, `bitness`), and live playback status string (e.g., `"DSD64 Native"`, `"DSD64 DoP"`, `"WASAPI PCM"`, `"Idle"`).
  * `POST /v1/driver` — body `{"clsid":"{...}"}` (updates `asio-bridge.json`; if a `.dsf` track is currently playing, performs crash-safe host respawn at current `position_ms`).
  * `POST /v1/control-panel` — spawns `asio-bridge-host --control-panel <active_clsid>`.
  * `POST /v1/log` — body `{"level":"Info","msg":"..."}` (appends JS addon diagnostic message into `plugin.log` tagged `[addon]`, honoring `config.log_level` and stripping/redacting any accidental token substrings).
  * `POST /v1/open-logs` — ensures `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\` exists and opens it in Windows Explorer (`ShellExecuteW(..., L"explore", ...)`).

---

## 7. Shared Configuration Schema (`asio-bridge.json`)

Location: `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` (world-readable, authenticated-users writable ACL provisioned by the WiX installer so non-elevated MediaMonkey sessions can switch DACs and save settings).

```json
{
  "schema_version": 1,
  "active_driver_clsid": "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}",
  "wasapi_mode": "Shared",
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
* `log_level`: `"Error"` | `"Warn"` | `"Info"` | `"Debug"` | `"Trace"` (default `"Info"`)
* `dsd_mode`: `"Auto"` | `"ForceDoP"`
* `bit_order`: `"Auto"` | `"LSB1"` | `"MSB1"`
* `silence_ms`: integer `0..1000` (default `100`)
* `settle_ms`: integer `0..500` (default `50`)

---

## 8. Structured Rotating Logging & DebugView Correlation

### 8.1 Log Files & Rotation Policy
* Directory: `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\` (per-user writable without elevation; zero cross-process file lock contention; deleted on true uninstall when `REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE`).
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
