# MediaMonkey 2024 qualification

Run this on the test computer after `verify_bridge.ps1` has passed. Quit MediaMonkey, including `MediaMonkeyEngine.exe`, before the script. The script plays through the default Windows device and the selected ASIO driver. Start MediaMonkey again only for the checklist below.

The iFi DAC on this computer is CLSID `{426061F8-AE6F-457B-9CEB-DF937A008053}`. Native DSD is `DSDInt8MSB1` through DSD512. DoP reaches DSD256.

## Commands

From the unpacked field kit:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File qualify\make_synthetic_dsf.ps1 -Destination qualify\synthetic.dsf
powershell -NoProfile -ExecutionPolicy Bypass -File qualify\verify_bridge.ps1 -RealDsf C:\path\to\a-real-track.dsf -OutDir results
```

`-RealDsf` is a normal `.dsf` file, or a `sacd-mmvfs` path that ends in `.dsf`. The script writes `results\verify_bridge_<UTC>.json` plus copies of `plugin.log` and `host.log`. Bring that folder back.

Then work through the rows in MediaMonkey 2024.2.2.3223. Mark each one pass or fail. Copy this file, filled in, into `docs/field_results/` with the results folder.

## Checklist

| # | Check | Pass/Fail | Notes |
| :--- | :--- | :--- | :--- |
| 1 | In *Tools → Options → Player → Audio Output (Plug-ins)*, select **ASIO DSD Bridge (Direct DSF / WASAPI PCM)**. Crossfade is off. Remove Silence is off. | | |
| 2 | Play a `sacd-mmvfs` virtual `.dsf` from an uncompressed DSD ISO, then one from a DST-compressed ISO. The DAC or its control panel shows DSD64, native or DoP, with no PCM conversion. | | |
| 3 | On a `.dsf`, seek, pause, and resume. Let a track play to the end. MediaMonkey advances to the next track, and the elapsed time and play count stay right. | | |
| 4 | Play `FLAC → DSF → FLAC → DSF` on the same USB DAC. WASAPI and ASIO hand off with no device-in-use lock and no relay pop. Repeat with **PCM Output Device** set to that DAC's Windows endpoint, then to the Windows default device. Unplug the stored device once: playback uses the default device, `plugin.log` has a `Warn`, and the stored choice returns when the device is plugged back in. | | |
| 5 | While a `.dsf` is playing, switch from USB DAC 1 to USB DAC 2 with the toolbar button. Audio continues on DAC 2 from about the same timestamp. | | |
| 6 | Open the plug-in's **Configure** dialog. Change `ForceDoP`, `silence_ms`, and set **Log Level** to `Debug`. **Open Logs Folder** and **ASIO Control Panel** both open. Quit MediaMonkey and start it again. `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` still has those values. | | |
| 7 | From the toolbar menu, **Open Logs Folder...** shows `plugin.log` and `host.log`. Optional: start Sysinternals DebugView with *Capture Win32* before a Debug run of MediaMonkey and confirm `[MM-ASIO-BRIDGE]` lines beside MediaMonkey's own trace. | | |
| 8 | Edit tags and cover art on a `.dsf` in MediaMonkey. `f_dsd.dll` is still the one MediaMonkey shipped. | | |
