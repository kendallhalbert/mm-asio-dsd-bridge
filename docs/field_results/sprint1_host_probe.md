# Sprint 1 Field Probe (iFi USB Audio Device)

Capability report from the test computer. The host only asked the driver questions: it created no buffers and started no stream.

| | |
| :--- | :--- |
| Evidence | `docs/field_results/list-drivers.json`, `docs/field_results/probe-ifi.json` |
| Recorded | 2026-12-07 |
| Host | `asio-bridge-host64.exe` (every driver below reports `host_bitness` 64) |
| DAC probed | iFi USB Audio Device, CLSID `{426061F8-AE6F-457B-9CEB-DF937A008053}` |

`probe-ifi.json` was delivered as `probe-NAME.json`, the placeholder name from `tools/field_kit/host_README.md`.

## Verdict

**The Sprint 1 field gate passes for the iFi DAC.** The driver is online, native DSD is supported as `DSDInt8MSB1` at DSD64, DSD128, DSD256 and DSD512, and DoP is supported through DSD256. With the default `Auto` profile the host plays this DAC in native DSD and bit-reverses a normal `.dsf` (`bits_per_sample` 1, oldest sample in bit 0) into MSB1.

## Installed drivers

| Driver | CLSID | Views | Host |
| :--- | :--- | :--- | :--- |
| ASIO4ALL v2 | `{232685C6-6548-49D8-846D-4141A3EF7560}` | x64 and x86 | 64-bit |
| FiiO ASIO Driver | `{6B3BA606-8664-4426-8994-0F1E6FE6199F}` | x64 and x86 | 64-bit |
| JRiver Media Center 36 | `{FBD8E51C-6638-4867-A3C9-D0C099CC51E0}` | x64 only | 64-bit |
| Realtek ASIO | `{A80362FF-CE76-4DD9-874A-704C57BF0D6A}` | x64 and x86 | 64-bit |
| iFi USB Audio Device | `{426061F8-AE6F-457B-9CEB-DF937A008053}` | x64 and x86 | 64-bit |

No driver is registered only as 32-bit, so this computer does not need `asio-bridge-host32.exe`.

## iFi report

| Field | Value |
| :--- | :--- |
| `ok` / `online` | true / true |
| Driver version | 1337 |
| Channels | 0 in, 2 out |
| PCM sample type | `Int32LSB` |
| Native DSD | supported, sample type `DSDInt8MSB1` |
| PCM buffer | min 32, max 8192, preferred 2048, granularity −1 (powers of two) |

| Rate | Native | DoP carrier | DoP accepted |
| :--- | :--- | :--- | :--- |
| DSD64 | yes | 176,400 Hz | yes |
| DSD128 | yes | 352,800 Hz | yes |
| DSD256 | yes | 705,600 Hz | yes |
| DSD512 | yes | 1,411,200 Hz | no |

The buffer line is the range `getBufferSize` returned while the driver was still in PCM mode. The probe switches to DSD only long enough to read the sample type and the native rates, then switches back, and it never calls `createBuffers`. During playback the engine asks for the buffer size again after the switch to DSD, so the callback size can differ from 2048.

## What playback will do

* **`Auto`:** native DSD. A `.dsf` with `bits_per_sample` 1 is bit-reversed on the way into `DSDInt8MSB1`. A file with `bits_per_sample` 8 is copied. The mode string is `DSD64 Native (MSB1)` (and the same form for 128, 256 and 512).
* **DoP fallback:** used only when native DSD is refused for that file. Frames are packed as `ASIOSTInt32LSB` (marker in the top byte, `0x00` in the low byte). DSD64, DSD128 and DSD256 have a carrier rate this DAC accepts.
* **`ForceDoP` on a DSD512 file:** the 1,411,200 Hz carrier is refused, so that combination fails on this DAC. Native DSD512 is accepted, so `Auto` is the profile that plays DSD512.
* **Channel count:** the DAC exposes two outputs, so a file with more than two channels is refused with an explicit error.

The FiiO ASIO driver is installed and was not probed. ASIO4ALL on this list is the same driver already probed on the development machine (`docs/dev_results/`), where native DSD is unsupported.
