# Sprint 3 — MediaMonkey 2024 JS Addon (`mmAsioDsdBridge` Toolbar Switcher & Track Watcher)

Implement Sprint 3 (`addon/mmAsioDsdBridge/`): UX Surface #1—the MediaMonkey 5 / 2024 Chromium JavaScript addon that notifies `out_asio_bridge.dll` of every track change, forwards addon diagnostic events to `plugin.log`, and adds a clean, skin-resilient ASIO DAC switcher menu button to MediaMonkey's toolbar.

Follow `@docs/asio_dop_spec.md` Sections 6.2 and 8 for loopback HTTP authentication, logging endpoints, and session discovery.

### Technical Requirements
1. **Addon Manifest (`addon/mmAsioDsdBridge/info.json`):**
   - Standard MediaMonkey 5/2024 addon metadata (`title`, `id`: `"mmAsioDsdBridge"`, `version`: `"1.0.0"`, `type`: `"general"`, `author`, `description`, `minAppVersion`: `"5.0.0"`).
   - Provide a clean monochrome SVG toolbar icon (`addon/mmAsioDsdBridge/icon.svg` — DAC/waveform glyph using `currentColor` so it adapts to dark and light MediaMonkey skins).

2. **Bridge Client & Session Discovery (`addon/mmAsioDsdBridge/bridgeClient.js`):**
   - Locate and read `%LOCALAPPDATA%\mm-asio-dsd-bridge\session.json` using MediaMonkey's built-in file I/O API (`app.filesystem.loadTextFromFileAsync` / `app.utils.getSpecialFolder` or `app.filesystem.getSpecialFolderPath`), automatically re-reading if a connection attempt fails (e.g., if the user switches output plugins and re-enables `ASIO DSD Bridge`).
   - Send authenticated `fetch()` calls (`X-Bridge-Token`) to `http://127.0.0.1:<port>`:
     - `notifyTrack(path, nextPath)` -> `POST /v1/track` (`next_path` omitted when `nextPath` is empty)
     - `getState()` -> `GET /v1/state`
     - `setDriver(clsid)` -> `POST /v1/driver`
      - `setWasapiDevice(id)` -> `POST /v1/wasapi-device` (`""` = Windows default)
      - `openControlPanel()` -> `POST /v1/control-panel`
     - `log(level, msg)` -> `POST /v1/log` (fire-and-forget; never throws; never includes token)
     - `openLogsFolder()` -> `POST /v1/open-logs`
   - Never throw unhandled promise rejections if the output plugin is not currently selected in MediaMonkey—degrade quietly to `"Bridge Inactive"` in the toolbar menu.

3. **Track Watcher (`addon/mmAsioDsdBridge/init.js`):**
    - Hook `app.listen(app.player, 'playbackState', ...)`. `trackChanged`, `play`, `listReordered` and the rest are states of that one event, not separate events (confirmed on the test computer, `docs/mm_host_behavior.md`).
    - On every `trackChanged`, every `play` AND every `listReordered` state, immediately resolve `app.player.getCurrentTrack()` and `app.player.getNextTrack()` (which may be nil, e.g. under shuffle) and push `track.path` plus the next track's path to `POST /v1/track` (also push the currently loaded track once on addon startup if present). Sending on `listReordered` keeps `next_path` current when shuffle changes the order; turning repeat-one on raises no event, so a `next_path` sent earlier can be stale. Sending on both `trackChanged` and `play` is deliberate: MediaMonkey does not fire `trackChanged` when the current track is restarted, and the plugin absorbs duplicates (`docs/asio_dop_spec.md` Section 5.1).
   - Emit concise addon lifecycle diagnostics via `bridgeClient.log("Debug", ...)` (startup session attach, track change notification sent, session reconnect).

4. **UX Surface #1 — Toolbar Menu Button (`addon/mmAsioDsdBridge/actions_add.js`):**
   - Register a standard toolbar action (`window.actions.asioDsdBridgeSwitcher`) using MediaMonkey's `_add.js` extension pattern so it integrates natively with all MediaMonkey skins and survives updates cleanly.
   - Clicking the toolbar icon fetches live `/v1/state` and opens a native MediaMonkey popup menu (`menu` / `submenu`) displaying:
     - Non-clickable status header showing the `/v1/state` status string verbatim: e.g., `Status: DSD64 Native (LSB1)`, `Status: WASAPI PCM`, `Status: WASAPI PCM (track path unknown)` or `Status: Idle`.
     - Separator.
     - One menu item per discovered ASIO driver (`<Description>`), with `checked: true` on the currently active `CLSID`. Clicking another driver calls `setDriver(clsid)` (triggering live crash-safe respawn if a `.dsf` is currently playing) and shows a brief non-intrusive toast/status notification.
      - Separator.
      - `PCM Output Device` submenu: `Windows default device`, then one item per `wasapi_devices` entry (friendly name, `(Windows default)` appended where `is_default`), `checked: true` on the entry matching `wasapi_device_id` (on `Windows default device` when it is empty). When `wasapi_device_available` is false, add a checked, non-clickable `Unavailable device (using Windows default)` item. Clicking an item calls `setWasapiDevice(id)` and shows a toast saying the change applies from the next track.
      - Separator.
      - `Open ASIO Control Panel...` -> calls `openControlPanel()`.
     - `Open Logs Folder...` -> calls `openLogsFolder()`.
     - `Refresh Drivers` -> re-queries `/v1/state`.

5. **`.mmip` Packager Script (`addon/package_mmip.ps1`):**
   - Zips `addon/mmAsioDsdBridge/*` with `info.json` at archive root into `out/mmAsioDsdBridge.mmip` (for standalone import fallback alongside direct MSI installation into `<MM_DIR>\Scripts\mmAsioDsdBridge\`).

6. **Automated Validation (`tests/addon/verify_addon.ps1`):**
   - Validate `info.json` schema, check all JS files for syntax errors (via Node `--check` if present or structural checks), verify `package_mmip.ps1` produces a valid `.mmip` zip with `info.json` at root, and run an end-to-end mock HTTP loopback test confirming the JS client payload format matches `out_asio_bridge.dll`'s HTTP contract (including `/v1/log` and `/v1/open-logs`).

### Verification Gate
**Dev gate (dev machine):**
- Run `addon/package_mmip.ps1` and `tests/addon/verify_addon.ps1` cleanly with exit code `0` (Node is installed on the dev machine, so the `node --check` path applies).

**Field gate (test computer):**
- Verify zero console errors when loading `mmAsioDsdBridge` in MediaMonkey 2024, and that `plugin.log` shows `[addon]` lines and a `"notified"` route for a played track. Also record, from `plugin.log`, whether `play` reaches the addon while the real `Open()` is still blocked in its handoff wait (the probe's `Open()` returned at once, so this is unmeasured), and the notification-to-`Open()` deltas for a same-track restart. Record the result in `docs/field_results/`.

**Result (2026-12-08):** dev gate passed on 2026-12-07 (`addon/package_mmip.ps1`, `tests/addon/verify_addon.ps1` exit 0). Field gate passed on `docs/field_results/plugin.log`, recorded in `docs/field_results/sprint3_addon.md`. Pid 36192 routed the first play and the same-track restart as `"notified"` with a 0 ms wait (signal 16 ms, then 0 ms). `Open()` did not block, so `play` was not observed inside the 250 ms handoff wait.
