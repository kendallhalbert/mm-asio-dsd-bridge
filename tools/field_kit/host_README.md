# ASIO host check (Sprint 1 field gate)

This checks what each DAC's ASIO driver offers. It does **not** play audio:
the commands only load the driver, ask questions and print a JSON report.

You need the test computer with the USB DAC(s) connected and powered on, and
the DAC's own ASIO driver installed. No MediaMonkey is needed for this step.

## What is in this folder

| File | Use |
| :--- | :--- |
| `asio-bridge-host64.exe` | 64-bit host. Use it for 64-bit ASIO drivers (nearly all of them). |
| `asio-bridge-host32.exe` | 32-bit host. Use it only for a driver that is installed in 32-bit form alone. |

## Steps

Open **Windows PowerShell** in this folder (`host`). Turn the amplifier or the
headphones down first: a DAC can click once when its driver is loaded or
switches mode.

1. List the installed ASIO drivers and note each `clsid`:

   ```powershell
   cmd /c ".\asio-bridge-host64.exe --list-drivers > list-drivers.json"
   Get-Content list-drivers.json
   ```

   Every driver has `"host_bitness": 64` or `32`. A driver that says `32` must
   be probed with `asio-bridge-host32.exe` instead of `asio-bridge-host64.exe`.

2. Probe each driver you intend to use. Replace `{CLSID}` with its `clsid`,
   including the braces, and pick a short file name for the DAC:

   ```powershell
   cmd /c ".\asio-bridge-host64.exe --probe {CLSID} > probe-NAME.json"
   Get-Content probe-NAME.json
   ```

   Example for ASIO4ALL v2:

   ```powershell
   cmd /c ".\asio-bridge-host64.exe --probe {232685C6-6548-49D8-846D-4141A3EF7560} > probe-asio4all.json"
   ```

   (`cmd /c` writes the file as plain UTF-8, which PowerShell's own redirection does not.)

   The command prints one JSON document and exits. An exit code of `0` means
   the driver answered (check with `$LASTEXITCODE`). Exit code `2` means it did
   not; the JSON still says why (`"online": false` for a DAC that is unplugged
   or switched off).

3. Copy `list-drivers.json` and every `probe-*.json` back to the development
   computer, into `docs/field_results/`.

## What the report tells us

* `native_dsd.supported` and `native_dsd.sample_type`: whether the driver has a
  native DSD mode, and whether it wants `DSDInt8LSB1` or `DSDInt8MSB1` bytes.
* `rates.<DSD rate>.native`: the DSD rates the driver accepts in native mode.
* `rates.<DSD rate>.dop`: whether the DoP carrier rate (176.4, 352.8, 705.6 or
  1411.2 kHz) is accepted.
* `pcm_sample_type`: the sample format DoP would be packed into.

If a DAC reports `"supported": false` for native DSD, the bridge uses DoP on
it, as long as the matching `dop` rate is `true`.

## Logs

Diagnostics go to `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\host.log`. The probe
does not write there; it only prints the JSON.
