# Sprint 3 Field Run (MediaMonkey addon)

`plugin.log` from the test computer after loading `mmAsioDsdBridge` and playing a non-DSF track, then starting that same track again.

| | |
| :--- | :--- |
| Evidence | `docs/field_results/plugin.log` |
| Recorded | 2026-12-08 |
| Player | MediaMonkey 2024, process `MediaMonkeyEngine.exe` |
| Session that counts | pid 36192, 19:23:38Z through 19:25:15Z |

Times below are the UTC timestamps in the log. The addon writes `track change notification sent` only after the plugin has accepted `POST /v1/track`, so those lines are later than the arrival time `Open` uses. `signal` in an `Open route` line is that arrival age.

## Verdict

**The Sprint 3 field gate passes on this log.** The addon attached, a played track was routed `"notified"`, and the same-track restart was also `"notified"` without entering the 250 ms handoff wait. `Open()` did not block on this run: the notification it used was already present. The script console is not in `plugin.log`; no exception dialog was delivered with this file.

## Session that counts (pid 36192)

| Time | Line | Reading |
| :--- | :--- | :--- |
| 19:23:38.184 | `[addon] startup session attach` | Addon found the plugin's session file. |
| 19:23:38.295 | `[addon] track change notification sent` | Startup notification of the track already loaded. `Open` is still 46 s away, and a later notification replaces this one. |
| 19:24:24.113 | `Open route notified pcm after 0 ms (signal 16 ms)` | First play. Waited 0 ms. The notification was 16 ms old, so `PollOpen` did not enter the 250 ms wait. PCM, then WASAPI shared. |
| 19:24:24.149 | `[addon] track change notification sent` | Ack 36 ms after `Open`. This is the completion of the request `Open` already consumed (about 52 ms after the 16 ms-old arrival). |
| 19:24:24.182 | `[addon] track change notification sent` | Second ack, 69 ms after `Open` returned. The log does not name the playback state. |
| 19:24:32.264 | `Pause` | |
| 19:24:48.941 | `Flush 0` | Seek to the start, then the restart. |
| 19:24:51.405 | `Close (early)` | Previous session did not play out. |
| 19:24:51.427 | `Open route notified pcm after 0 ms (signal 0 ms)` | Same-track restart, 22 ms after `Close`. Waited 0 ms. The notification arrived in the same millisecond as `Open`, still before the wait. |
| 19:24:51.469 | `[addon] track change notification sent` | Ack 42 ms after this `Open`. |
| 19:24:51.482 | `[addon] track change notification sent` | Second ack, 55 ms after `Open` returned. |
| 19:24:56.894 | `Pause` | |
| 19:25:15.453 | `Close (early)` | |

## What the wait question came out as

`play` did not arrive while `Open()` was blocked, because `Open()` was not blocked. Both routes were `"notified"` at `PollOpen`:

- First play: notification 16 ms before `Open`, wait 0 ms. A second ack follows `Open` by 69 ms, so that later event is after `Open` returned. The two lines are the same text, so the log does not say which one is `trackChanged` and which is `play`. The order matches the probe: one notification before `Open`, another after it.
- Same-track restart: notification age 0 ms, wait 0 ms, 22 ms after `Close (early)`. A second ack follows by 55 ms. The restart did not fall through to the 250 ms timeout, and it did not use the predicted-same-path rule. A playback notification was already waiting when `Open` polled.

`kHandoffWaitMs` stays 250 ms. This run did not exercise that wait.

## Earlier process in the same file

Pid 17212 at 18:28:29Z is the load from before `bridgeClient.js` was required only at startup. `Open route none pcm after 250 ms (signal 0 ms)` is the full handoff wait with no notification. The next `[addon] track change notification sent` lines are at 18:29:01Z, 31 s after `Open` returned. That `Open` is not the measurement above.
