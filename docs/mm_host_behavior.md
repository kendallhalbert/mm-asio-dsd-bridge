# MediaMonkey Host Behaviour (Section 9.1 Probe Results)

Answers to the five questions in `docs/asio_dop_spec.md` Section 9.1, taken from one probe run on the test computer.

| | |
| :--- | :--- |
| Evidence | `docs/field_results/probe_merged.log` (726 output-plugin lines, 143 addon lines) |
| Run | 2026-12-05 23:55 to 2026-12-06 00:04 UTC, one MediaMonkey session |
| Host process | `C:\Program Files (x86)\MediaMonkey 5\MediaMonkeyEngine.exe`, 32-bit |
| Probe | `out_mm_probe.dll` and the `mmProbe` addon from the Sprint 0 field kit |
| Coverage | 20 `Open()` calls, 18 track boundaries, 15 seeks, 20 pause or resume calls |

All times below are in milliseconds. "Before" and "after" are relative to the `Open()` call for the same track.

## Verdict

**The Section 5.1 design stands.** MediaMonkey called `Close()` and then `Open()` at every one of the 18 track boundaries, including DSF to DSF in the same format, so the plugin can route each track at `Open()`.

The measurements change two rules in Section 5.1 and leave both constants as they were. They also show three things Sprint 2 must allow for: the plugin is called from several threads, `Quit()` is not always called, and the process that loads the plugin is `MediaMonkeyEngine.exe`. The details are under [Consequences](#consequences).

Four things were not measured; see [Not covered](#not-covered).

## Tracks

| Label | File | `Open()` format |
| :--- | :--- | :--- |
| A1 | `8-Hive.flac` | 44100 Hz, 2 ch, 16 bit |
| A2 | `11-Transistor.flac` | 44100 Hz, 2 ch, 16 bit |
| D1 | `02 - I'm Not In Love.dsf` | 88200 Hz, 2 ch, 24 bit |
| D2 | `01 - he Look Of Love.dsf` | 88200 Hz, 2 ch, 24 bit |
| D3 | `01 - Invitation.dsf` | 176400 Hz, 2 ch, 24 bit |
| A3 | `01-Owner Of A Lonely Heart.flac` | 96000 Hz, 2 ch, 24 bit |

Queue order was A1, A2, D1, D2, D3, A3.

## Every `Open()` in the run

`stop`, `trackChanged` and `play` are the addon's `playbackState` events. A negative number means the event reached the addon before `Open()`; a blank means MediaMonkey did not raise it. "How" is inferred from the playback script and the surrounding lines.

| # | `Open()` UTC | Track | How | `Close()` to `Open()` | Unplayed at `Close()` | `stop` | `trackChanged` | `play` |
| ---: | :--- | :--- | :--- | ---: | ---: | ---: | ---: | ---: |
| 1 | 23:55:47.420 | A1 | Start from stopped | | | | -40 | +26 |
| 2 | 23:56:06.238 | A2 | Natural advance | 35 | 0 | -32 | -26 | +4 |
| 3 | 23:56:15.923 | D1 | Natural advance | 55 | 0 | -20 | -13 | +6 |
| 4 | 23:56:29.428 | D2 | Natural advance | 66 | 0 | -35 | -29 | +6 |
| 5 | 23:56:42.646 | D3 | Natural advance | 27 | 0 | -13 | -7 | +5 |
| 6 | 23:57:05.320 | A3 | Natural advance | 50 | 0 | -47 | -40 | +3 |
| 7 | 23:57:36.838 | A1 | Start after end of list | | | | -12 | +2 |
| 8 | 23:57:43.731 | A2 | Next | 13 | 460 | -4 | +2 | +8 |
| 9 | 23:57:53.313 | D1 | Next | 6 | 456 | +21 | +28 | +34 |
| 10 | 23:57:59.816 | D2 | Next | 3 | 482 | +1 | +6 | +23 |
| 11 | 23:58:08.253 | D3 | Next | 14 | 473 | +21 | +27 | +32 |
| 12 | 23:58:20.267 | D2 | Previous | 20 | 475 | +2 | +8 | +14 |
| 13 | 23:58:42.444 | D1 | Other track chosen while paused | 31 | 489 | -13 | -7 | +6 |
| 14 | 23:58:58.909 | D1 | Same track restarted while playing | 3 | 489 | | | +3 |
| 15 | 00:00:04.028 | A1 | Other track chosen while paused | 25 | 490 | -20 | -14 | +26 |
| 16 | 00:00:23.019 | A1 | Same track restarted while playing | 2 | 465 | | | +2 |
| 17 | 00:01:53.965 | D1 | Natural advance, shuffle on | 3 | 0 | 0 | +6 | +28 |
| 18 | 00:03:33.367 | D1 | Natural advance, repeat one | 3 | 0 | +1 | | +4 |
| 19 | 00:04:07.582 | A3 | Other track chosen while paused | 47 | 493 | -34 | -28 | +3 |
| 20 | 00:04:13.620 | A1 | Next, repeat all (wraps to first) | 32 | 469 | -3 | +3 | +8 |

## Answers

### 1. Does MediaMonkey call `Close()` + `Open()` at every track boundary?

**Yes, at all 18 boundaries observed.**

| Boundary | Natural advance | Manual |
| :--- | :--- | :--- |
| PCM to PCM, same format | Row 2 | Rows 8, 16 |
| PCM to PCM, different format | | Row 20 |
| PCM to DSF | Rows 3, 17 | Row 9 |
| DSF to DSF, same `Open()` format | Rows 4, 18 | Rows 10, 12, 13, 14 |
| DSF to DSF, different `Open()` format | Row 5 | Row 11 |
| DSF to PCM | Row 6 | Rows 15, 19 |

- `Close()` always came first. The gap to the next `Open()` was 2 to 66 ms.
- The output was reopened even when the same track restarted (rows 14, 16, 18).
- Each `Open()` ran on a new thread.

### 2. How long between the addon's events and `Open()`?

| Situation | Rows | `trackChanged` | `play` |
| :--- | :--- | :--- | :--- |
| Natural advance, sequential | 2 to 6 | 7 to 40 before | 3 to 6 after |
| Natural advance, shuffle | 17 | 6 after | 28 after |
| Natural advance, repeat one | 18 | not raised | 4 after |
| Next or Previous while playing | 8 to 12, 20 | 2 to 28 after | 8 to 34 after |
| Other track chosen while paused or stopped | 1, 7, 13, 15, 19 | 7 to 40 before | 2 to 26 after |
| Same track restarted | 14, 16 | not raised | 2 to 3 after |

- **`trackChanged` was raised for every change of track (17 of 17) and never when the same track started again (3 of 3).** It arrived between 40 ms before and 28 ms after `Open()`.
- **`play` followed every `Open()` (20 of 20), always after it,** by 2 to 34 ms.
- The latest event that named the new track arrived 34 ms after `Open()`.
- At a boundary the first addon event is `stop`, and its `current` already names the new track. It arrived 3 to 35 ms after `Close()`. No event for the next track arrived before the current track's `Close()`.
- Stop followed by Play of the same track was not measured (see [Not covered](#not-covered)).

### 3. Which `Open()` parameters does `f_dsd.dll` produce for a `.dsf`?

| File | `samplerate` | `numchannels` | `bitspersamp` | `bufferlenms` | `prebufferms` |
| :--- | ---: | ---: | ---: | ---: | ---: |
| D1, D2 | 88200 | 2 | 24 | -1 | -1 |
| D3 | 176400 | 2 | 24 | -1 | -1 |

- 88200 Hz is DSD64 (2.8224 MHz) divided by 32. On that ratio D3 is DSD128, but the log does not record the DSD rate of the files, so this is an inference.
- PCM tracks arrive in their native format (44100/16, 96000/24).
- `bufferlenms` and `prebufferms` were -1 on all 20 calls.
- A `.dsf` cannot be told from an 88.2 kHz or 176.4 kHz 24-bit PCM file by its `Open()` parameters. The track path from the addon is required.

### 4. What does `Flush(t)` carry, and what is the call order at pause and at end of track?

**Seek (15 calls):**
- `t` is the absolute target position in the track, in ms (for example `Flush t=166895`). Pressing Previous more than a few seconds into a track calls `Flush(0)` with no `Close()` or `Open()`.
- `Flush` runs on the playback thread, and the next `Write` follows within 21 ms.
- Seeking while paused (2 cases) still calls `Flush`. MediaMonkey refills the buffer while staying paused and does not call `Pause(0)`.
- The addon's `seekChange` arrived between 80 ms before and 3 ms after `Flush`.

**Pause (12 calls) and resume (8 calls):**
- `Pause(1)` and `Pause(0)` each arrive on a short-lived thread of their own, not the playback thread. No `Flush` accompanies them.
- While paused, MediaMonkey keeps polling `CanWrite` about 33 times a second and keeps writing until the buffer is full.
- Choosing another track while paused calls `Close()` directly (rows 13, 15, 19). There is no `Pause(0)` first, and the next `Open()` is expected to start unpaused.

**End of track (8 natural ends, 7 of them followed by another track):**
1. MediaMonkey stops calling `Write`.
2. It polls `IsPlaying()` about every 20 ms. The first poll came 461 to 486 ms before the end, which is the audio still buffered.
3. When `IsPlaying()` returns 0 it calls `Close()` within the same millisecond.
4. The next `Open()` follows 3 to 66 ms later. At the end of the list there is no `Open()` and the addon gets `completeEnd`.

There is no `Flush` and no `Pause` at the end of a track. `IsPlaying()` was not called at any other time.

**Skip or restart:** `Close()` arrives directly, with 456 to 493 ms of audio still buffered. There is no `Flush` and no `IsPlaying()` poll.

### 5. Does `getNextTrack()` name the track that plays next?

**Yes for every forward move observed (12 of 12). No when the user picks the track.**

| Order | Transitions | `next` matched the track that played |
| :--- | ---: | ---: |
| Sequential, natural advance | 5 | 5 |
| Sequential, Next button | 4 | 4 |
| Shuffle, natural advance | 1 | 1 |
| Repeat one, natural advance (`next` equals `current`) | 1 | 1 |
| Repeat all, Next from the last track (wraps to the first) | 1 | 1 |
| Previous button | 1 | 0 |
| Other track chosen by the user | 3 | 0 |
| Same track restarted (not under repeat one) | 2 | 0 |

- At the end of the list `next` is empty.
- Turning shuffle on raised `listReordered` and `next` changed at once.
- Turning repeat one on raised no event. `next` had changed by the following event, so a `next` reported earlier can be stale.

## Other observations

**Threads.** At least four kinds of thread call the plugin:
- A playback thread, new for each `Open()`, runs `Open`, `Write`, `CanWrite`, `Flush`, `IsPlaying` and `Close`. `SetVolume` and `SetPan` also arrived on it.
- A short-lived thread delivers each `Pause` call.
- One long-lived thread calls the plugin throughout playback and goes quiet during pause. This matches the `GetOutputTime()` poll, about 40 times a second.
- One more thread ran `Config` (presumably the UI thread) and made no other call.

**Write pattern.**
- `Write` carried 576 frames (2304 bytes at 16 bit, 3456 bytes at 24 bit) at every sample rate, with a shorter final write at the end of a track.
- MediaMonkey polled `CanWrite` 125 to 200 times a second and never called `Write` with more than `CanWrite` had offered (0 refused writes).
- It kept the probe's 500 ms buffer nearly full, so `CanWrite` is the only throttle.
- `GetWrittenTime()` was never called.
- `SetVolume(247)` and `SetPan(0)` arrived once, right after the first `Open()`. The probe logs these only when the value changes, so repeated identical calls would not show.

**Processes, `Init()` and `Quit()`.** Fifteen `MediaMonkeyEngine.exe` processes called `Init()` over the evening.

| Kind | Count | `Quit()` logged | Notes |
| :--- | ---: | ---: | :--- |
| Exited 2.3 to 3.5 s after `Init()` (one after 94 s) | 6 | 6 | Each was followed about 1 s later by a process of the next kind |
| Started about 1 s after one of the above | 6 | 0 | Includes the process that did all 20 `Open()` calls; the addon started in 5 of them |
| Others | 3 | 1 | The last one ran for 2 h 50 min and logged `Quit()` |

- Each short-lived process logged `Quit()` before its follower called `Init()`. Eight of the 15 processes never logged `Quit()`, so when they ended is unknown.
- **Why MediaMonkey starts a short-lived process first is not known.** What is established is that `Init()` runs in processes that never play, and that the process that plays can end without `Quit()`.

**Install layout.** The installation folder is `C:\Program Files (x86)\MediaMonkey 5\` and the data folder is `%APPDATA%\MediaMonkey5\`, although the product is named MediaMonkey 2024.

**Addon API.** These guesses in the probe addon were confirmed: `app.filesystem.getDataFolder()`, `saveTextToFileAsync` with `append`, the `playbackEnd` and `seekChange` events, and the `trackPositionMS`, `isPlaying` and `paused` properties. `playbackState` also reported states the documentation does not list: `volumeChanged`, `playerChanged`, `castingModeOff` and `completeEnd`.

## Not covered

| Gap | Why | Effect |
| :--- | :--- | :--- |
| Stop, then Play of the same track | Where the script said Stop, the log shows `Pause(1)` and the addon state `pause`. No `stop` state was seen except at track boundaries and once at the very end. | Question 2 has no figure for this case. Rows 14 and 16 (same track restarted) are the closest evidence. |
| Whether `play` reaches the addon while `Open()` is still blocked | The probe's `Open()` returns at once. | Measured in `docs/field_results/sprint3_addon.md`. The real `Open()` did not block: the notification was already present (16 ms before the first play, the same millisecond as the same-track restart). A second notification was acknowledged after `Open` returned. The 250 ms wait was not entered. |
| Shuffle | One transition instead of three. | Question 5's shuffle answer rests on one sample. |
| DSD256, and the DSD rate of D3 | No DSD256 file; the log does not record DSD rates. | The `Open()` format for DSD256 is unknown (352800 Hz is expected on the divide-by-32 ratio). |

The run was a single session on an idle machine with a silent output. Delays under a real output and a busy UI may be longer. Crossfade and Remove Silence are assumed off, as the script asked; the log cannot show their state.

## Consequences

### Section 5.1 routing

1. **Routing at `Open()` is kept.** Answer 1 has no boundary where the output stayed open.
2. **`kHandoffWaitMs` stays 250 ms and `kLateCorrectionMs` stays 2000 ms.** The latest notification arrived 34 ms after `Open()`, which leaves the wait about seven times the worst case seen.
3. **The timeout prediction now depends on how the previous session ended.** The old rule always predicted `next_path`. That is wrong when the same track restarts, which is exactly when no `trackChanged` arrives.
   - Previous session played to its end: predict `next_path` (right 7 of 7 times).
   - Previous session was closed early, or there was none: predict the same `path`, because silence from the addon means the track did not change.
4. **A late notification now corrects a `"notified"` route too.** No notification for the next track ever arrived before the current track's `Close()`, so a different path arriving within 2000 ms of `Open()` belongs to that `Open()`. This closes the case where a stale notification is consumed by the wrong `Open()`.
5. **The addon also re-sends on `listReordered`,** so `next_path` follows a shuffle change. `trackChanged` is a state of the `playbackState` event, not an event of its own.

### Sprint 2 (plugin)

- **Thread safety:** `Pause` and `GetOutputTime` arrive on other threads while the playback thread is inside `Write` or a blocked `Open()`. `GetOutputTime` must never block.
- **Blocking in `Open()` is safe for the UI:** it runs on the playback thread, not the UI thread.
- **`IsPlaying()` is the only drain signal.** MediaMonkey closes the output the moment it returns 0, so in DSD mode it must stay 1 until the host reports end of file and drain complete.
- **Pacing:** `CanWrite` must do the throttling in DSD mode, and it must keep accepting data while paused until its buffer is full.
- **`Close()` while paused** must leave the next `Open()` unpaused.
- **`session.json`:** `Quit()` deletes it only if it still names this process, and nothing may depend on `Quit()` being called. A stale file must be harmless; the addon already re-reads it when a connection fails.
- **Orphaned host:** the host exits when its pipe closes (Sprint 1), which covers a MediaMonkey process that ends without `Close()` or `Quit()`.
- **Optional diagnostic:** log `Warn` when a `.dsf` route meets an `Open()` format that is not 24 bit at 1/32 of the file's DSD rate. It would expose a mis-route in the log.

### Sprint 5 (installer)

- The process that loads the plugin is `MediaMonkeyEngine.exe`. The bitness check, the running-process check and `CloseApplication` must cover it as well as `MediaMonkey.exe`.
