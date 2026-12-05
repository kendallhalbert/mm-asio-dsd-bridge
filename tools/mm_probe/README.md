# MediaMonkey host-behaviour probe

The ASIO DSD bridge depends on how MediaMonkey drives its output plug-in at track boundaries, and that behaviour is not documented. This probe records it. It answers the five questions in `docs/asio_dop_spec.md` section 9.1, and Sprint 2 does not start until they are answered.

Run it once on the test computer (MediaMonkey 2024.2.2.3223). It takes about 15 minutes.

**The probe plays no sound.** While `MM Probe` is the selected output, MediaMonkey behaves as if it were playing: the position advances and tracks change, but nothing reaches the DAC. That is intended.

## What is in the kit

| File | Purpose |
| :--- | :--- |
| `out_mm_probe.dll` | 32-bit output plug-in. Accepts audio at real-time rate, discards it, and logs every call MediaMonkey makes. |
| `mmProbe.mmip` | Addon. Logs every player event with the current and the next track path. |
| `merge_probe_logs.ps1` | Merges the two logs into `probe_merged.log`. |

Neither component changes the library, tags, or any MediaMonkey setting other than the output plug-in you select in step 3.

## Install

1. Close MediaMonkey. Copy `out_mm_probe.dll` into the `Plugins` folder of the MediaMonkey installation, normally `C:\Program Files (x86)\MediaMonkey 2024\Plugins\`. Windows asks for administrator approval.
2. Start MediaMonkey. Open **Tools > Addons**, choose **Add**, select `mmProbe.mmip`, and restart MediaMonkey when it asks. After the restart a toast reads `MM Probe is logging player events to <path>`. Write that path down in case step 3 of "Collect the logs" cannot find the file.
3. Open **Tools > Options > Player > Audio Output**. Note which output plug-in is selected now, so you can restore it. Select **MM Probe (silent, logs calls)**.
4. In the playback options, turn **Crossfade** and **Remove Silence** off. The bridge requires both off, so the probe must measure that configuration.

## Tracks

Any five tracks work as long as two are `.dsf` and three are PCM. Tracks of 30 seconds or more are enough, because the script seeks to the end.

| Name below | Content |
| :--- | :--- |
| `A1`, `A2` | Two PCM tracks with the **same** sample rate, bit depth and channel count, for example two tracks from one CD rip (FLAC 44.1 kHz/16-bit). |
| `A3` | A PCM track with a **different** format, for example 96 kHz/24-bit. If you have none, use any third PCM track. |
| `D1`, `D2` | Two `.dsf` tracks. DSD64 is enough. If you also have a DSD128 or DSD256 file, add it as `D3` at the end of the queue. |

Clear **Now Playing** and add the tracks in this order: `A1, A2, D1, D2, A3` (then `D3` if you have it). Turn **Shuffle** and **Repeat** off.

## Playback script

Follow the steps in order. "Seek near the end" means click the seek bar about five seconds before the end of the track and let the track finish on its own. Timing does not need to be exact, but leave a gap of at least three seconds between two actions so they are easy to tell apart in the log.

### Run 1: natural advance (questions 1, 3, 5)

1. Double-click `A1`. Wait 10 seconds.
2. Seek near the end of `A1`. Let it advance to `A2`. Wait 10 seconds.
3. Seek near the end of `A2`. Let it advance to `D1`. Wait 10 seconds.
4. Seek near the end of `D1`. Let it advance to `D2`. Wait 10 seconds.
5. Seek near the end of `D2`. Let it advance to `A3`. Wait 10 seconds.
6. If you have `D3`: seek near the end of `A3`, let it advance to `D3`, wait 10 seconds.
7. Press **Stop**.

### Run 2: manual skip (questions 1, 2)

1. Double-click `A1`. Wait 5 seconds.
2. Press **Next** four times, waiting 5 seconds after each press. This passes `A2`, `D1`, `D2`, `A3`.
3. Press **Previous** twice, waiting 5 seconds after each press. This goes back to `D2`, then `D1`.
4. Press **Stop**.

### Run 3: same track, pause, seek (questions 2, 4)

1. Double-click `D1`. Wait 5 seconds.
2. Press **Stop**. Wait 3 seconds. Press **Play**. Wait 5 seconds.
3. Double-click `D1` again while it plays. Wait 5 seconds.
4. Press **Pause**. Wait 5 seconds. Press **Play** to resume. Wait 5 seconds.
5. Seek to about the middle of the track. Wait 5 seconds. Seek back to about the first quarter. Wait 5 seconds.
6. Press **Pause**. While paused, seek to about the middle. Wait 3 seconds. Press **Play** to resume. Wait 5 seconds.
7. Press **Stop**.
8. Repeat steps 1 to 7 with `A1` instead of `D1`.

### Run 4: shuffle and repeat (question 5)

1. Turn **Shuffle** on. Double-click `A1`. Wait 5 seconds.
2. Three times: seek near the end and let MediaMonkey pick the next track. Wait 5 seconds after each change.
3. Press **Stop**. Turn **Shuffle** off.
4. Set **Repeat** to repeat the current track (repeat one). Double-click `D1`. Seek near the end and let it restart. Wait 5 seconds. Do it once more.
5. Press **Stop**. Turn **Repeat** off.
6. Set **Repeat** to repeat all. Double-click `A3` (or `D3`, whichever is last). Seek near the end and let it wrap to `A1`. Wait 5 seconds.
7. Press **Stop**. Turn **Repeat** off.

## Collect the logs

1. Close MediaMonkey. The plug-in writes its last lines when MediaMonkey unloads it.
2. Open PowerShell in the folder that holds `merge_probe_logs.ps1` and run:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\merge_probe_logs.ps1
   ```

3. If the script reports that it cannot find `probe_addon.log`, pass the path from the toast:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\merge_probe_logs.ps1 -AddonLog "C:\path\from\the\toast\probe_addon.log"
   ```

4. Send back `probe_merged.log`, written to the current folder. It goes into `docs/field_results/` in the repository.

`probe_merged.log` contains the full paths of the tracks you played, and nothing else from the library. Read it before sending if folder or file names are private.

If you had to deviate from the script (a track would not play, a step was repeated), say so when you send the log. The log is still useful.

## Remove

1. In **Tools > Options > Player > Audio Output**, select the output plug-in you noted in step 3 of "Install". Do this **before** deleting the DLL, otherwise MediaMonkey starts with no working output selected.
2. Restore **Crossfade** and **Remove Silence** if you changed them.
3. In **Tools > Addons**, uninstall **MM Probe (playback event logger)**.
4. Close MediaMonkey and delete `out_mm_probe.dll` from the `Plugins` folder.
5. Optionally delete the logs: `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\probe_out.log*` and the `probe_addon.log` named in the toast.

## Reading the logs

`probe_out.log` (output plug-in), one line per transport call:

```
2026-12-05T18:04:11.497Z [INFO] [4120:5332] [probe] Close was_open=1 session_written_bytes=5292000 written_ms=30000 output_ms=30000 unplayed_ms=0
2026-12-05T18:04:11.502Z [INFO] [4120:5332] [probe] Open samplerate=88200 numchannels=2 bitspersamp=24 bufferlenms=0 prebufferms=0 -> 500
```

`[4120:5332]` is process id and thread id. `Write`, `CanWrite`, `IsPlaying`, `GetOutputTime` and `GetWrittenTime` are called hundreds of times a second, so they are not logged one line each. Instead:

- the first `Write` after each `Open` or `Flush` gets its own line;
- `IsPlaying` gets a line whenever its answer changes;
- once a second, and before every transport line, one `calls:` line gives the call counts and the last return value of each.

`probe_addon.log` (addon), one line per player event:

```
2026-12-05T18:04:11.482Z [addon] state=trackChanged current="D:\Music\D1.dsf" next="D:\Music\D2.dsf" position_ms=0 playing=true paused=false
```

Both clocks are the Windows system clock in UTC, so the merged order is meaningful down to a few milliseconds. The addon timestamp is taken when MediaMonkey delivers the event to the addon, which is the moment the bridge addon could act on it.

## What the answers decide

| Question | Look for | Decides |
| :--- | :--- | :--- |
| 1. `Close` + `Open` at every boundary? | A `Close` and an `Open` line between the last `Write` of one track and the first `Write` of the next, in Runs 1 and 2, for each of `A1→A2`, `A2→D1`, `D1→D2`, `D2→A3`. | Whether routing by `Open()` (spec section 5.1) is sufficient. If the output stays open across a boundary that involves a `.dsf`, the design is revised before Sprint 2. |
| 2. Event-to-`Open` delay | Time from the `ADDON state=trackChanged` or `state=play` line to the next `OUT ... Open` line, and which comes first. | `kHandoffWaitMs` and `kLateCorrectionMs`. |
| 3. `Open` parameters for `.dsf` | `samplerate`, `numchannels`, `bitspersamp` on the `Open` lines for `D1`, `D2`, `D3`. | How the plug-in recognises and discards the PCM that `f_dsd.dll` produces. |
| 4. `Flush`, pause, end of track | `Flush t=` values in Run 3; order of `Pause`, `Flush`, `IsPlaying -> 0`, `Close` at pause and at the end of a track. | Seek, pause and end-of-track handling in the plug-in. |
| 5. Is `next` accurate? | Whether `next="..."` on one event equals `current="..."` on the following `trackChanged`, in Runs 1 and 4. | Whether the predicted route is kept. |
