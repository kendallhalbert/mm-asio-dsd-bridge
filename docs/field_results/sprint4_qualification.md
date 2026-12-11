# Sprint 4 qualification (partial)

Filled from the MediaMonkey 2024 log the test computer pasted on 2026-12-10. Pid 23832, 22:59:32Z through 23:01:50Z. The track was `T:\10cc\10cc - The Original Soundtrack\02 - I'm Not In Love.dsf`. PCM opened on **Speakers (iFi (by AMR) HD+ USB Audio)**, which was the Windows default.

Rows marked Pass are the ones that log shows. The others were not in this run.

| # | Check | Pass/Fail | Notes |
| :--- | :--- | :--- | :--- |
| 1 | Output plug-in is **ASIO DSD Bridge (Direct DSF / WASAPI PCM)**. Crossfade off. Remove Silence off. | Pass for the plug-in. Crossfade and Remove Silence were not in the log. | `output plugin initialized`, then PCM and DSF routes. |
| 2 | `sacd-mmvfs` uncompressed ISO, then DST-compressed ISO. DAC shows DSD64, native or DoP. | Not run | The file was a normal `.dsf` on `T:\`, not a `sacd-mmvfs` path. The log does not record the DAC panel. |
| 3 | Seek, pause, and resume on a `.dsf`. Play through to the next track. Elapsed time and play count stay right. | Seek and pause only | `Flush 106326`, `Flush 0`, `Flush 107909`, and `Pause` during the DSF session. Every `Close` in this run is `Close (early)`. No end-of-track advance, elapsed time, or play count. |
| 4 | `FLAC → DSF → FLAC → DSF` on the same DAC, then PCM device set to the DAC, then Windows default, then with the stored device unplugged. | Pass for one handoff. The other three setups were not run. | PCM on the iFi, then DSF on `asio-bridge-host64.exe`, then PCM again. The iFi endpoint returned after 723 ms and 678 ms (`PCM device returned after …`). The next PCM-to-PCM open did not wait and still selected the iFi. No `0x8889000A`. The log does not mention a relay pop. The stored endpoint `{0.0.0.00000000}.{70e1487b-2208-4d8b-ba2c-8d301c962621}` was not re-selected by hand, and the device was not unplugged. |
| 5 | Toolbar switch from DAC 1 to DAC 2 during a `.dsf`, same timestamp. | Not run | Only the iFi was used. |
| 6 | Configure: `ForceDoP`, `silence_ms`, Log Level `Debug`, Open Logs Folder, ASIO Control Panel, values survive a restart. | Not run | |
| 7 | Toolbar **Open Logs Folder...** shows `plugin.log` and `host.log`. | Not run | |
| 8 | Tag and cover-art edit. `f_dsd.dll` still the MediaMonkey copy. | Not run | |
