# Sprint 5 — WiX Toolset v5 x64 MSI Installer & 6-Page Setup Wizard (Clean Uninstall / Reinstall Hardened)

Implement Sprint 5 (`installer/`): UX Surface #3—a production **WiX Toolset v5 x64 MSI** (`mm-asio-dsd-bridge.msi`) using `WixToolset.Util.wixext` (`xmlns:util="http://wixtoolset.org/schemas/v4/wxs/util"`) and a C++ custom action DLL (`mm_asio_bridge_ca.dll`). The installer must deploy the mixed-bitness bridge cleanly, support standard and portable MediaMonkey installs, probe ASIO drivers safely out-of-process, emit clean MSI diagnostic log records, and guarantee **100% deterministic uninstall, reinstall, and major upgrade semantics** with zero orphaned files or reboot prompts.

### Technical Requirements
1. **C++ Custom Action DLL (`installer/ca/mm_asio_bridge_ca.cpp`, compiled as x64 DLL):**
   Implement immediate (UI validation) and deferred (privileged commit) custom actions. Emit structured diagnostic messages into Windows Installer's log (`msiexec /l*v install.log`) via `MsiProcessMessage(INSTALLMESSAGE_INFO, ...)` for every step. **NEVER call `CoCreateInstance` on an ASIO driver inside `msiexec.exe`!**
   - `DetectMediaMonkey`: only runs if `MM_DIR` is still empty after the Remember Property registry search; checks `%ProgramFiles(x86)%\MediaMonkey 5` and HKLM/HKCU Uninstall keys for MediaMonkey 5 / 2024, verifies `MediaMonkey.exe` and `Plugins\` exist, and populates `MM_DIR`.
   - `ValidateMediaMonkeyDir`: validates user-browsed `MM_DIR` (supports portable installs) contains `MediaMonkey.exe` and writable/creatable `Plugins\` and `Scripts\` folders.
   - `CheckRunningProcesses` (immediate, scheduled in BOTH `InstallUISequence` and `InstallExecuteSequence` for install, modify, upgrade, AND uninstall): checks whether `MediaMonkey.exe` is running (sets `MM_RUNNING=1`).
   - `TerminateStrayBridgeHosts` (deferred, elevated, scheduled before `InstallFiles` and `RemoveFiles` on install, upgrade, and uninstall): enumerates and cleanly terminates any lingering `asio-bridge-host64.exe` or `asio-bridge-host32.exe` processes so host binaries are never locked.
   - `EnumerateAsioDrivers`: reads `HKLM\SOFTWARE\ASIO` and `HKLM\SOFTWARE\WOW6432Node\ASIO` via `src/common/asio_registry`, populates the MSI `ComboBox` table dynamically for `ACTIVE_ASIO_CLSID`, and pre-selects the existing `active_driver_clsid` from `asio-bridge.json` on upgrade, modify, or reinstall.
   - `ProbeSelectedAsioDriver`: extracts/invokes `asio-bridge-host64.exe --probe <CLSID>` (or `host32.exe` for 32-bit-only drivers) as a child process with a strict **3,000 ms timeout**; logs result/timeout to MSI log and populates MSI UI display properties (`PROBE_STATUS_TEXT`, `DSD_MODE`, `BIT_ORDER`). If the DAC is powered off or times out, reports `"Driver registered; DAC currently offline"` cleanly without blocking selection.
   - `WriteBridgeConfigAndAcls` (deferred, elevated, scheduled on install/upgrade/modify): ensures `%ProgramData%\mm-asio-dsd-bridge\` exists with NTFS ACL granting `Authenticated Users` `Modify` rights (so non-elevated MediaMonkey sessions can switch DACs from the toolbar and save `Config()` edits); merges/writes `asio-bridge.json` (defaulting `log_level` to `"Info"` on fresh install while preserving existing `log_level` and all per-`CLSID` profiles on upgrade or reinstall).
   - `CleanupRuntimeAndOptionalConfig` (deferred, elevated, **strictly conditioned on `REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE`**):
     - Always removes runtime artifacts under `%LOCALAPPDATA%\mm-asio-dsd-bridge\` (`session.json`, the `logs\` directory including `plugin.log`, `host.log`, and rotated `.1`..`.3` archives, and the parent directory if empty—complementing per-user `util:RemoveFolderEx` / `RemoveFile`).
     - Deletes `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` and the `%ProgramData%\mm-asio-dsd-bridge\` directory **ONLY** when `DELETE_CONFIG_ON_UNINSTALL="1"`.

2. **WiX Toolset v5 MSI Project (`installer/msi/`):**
   - **WiX "Remember Property" Pattern for `MM_DIR` (Mandatory for Portable & Non-Default Uninstall/Upgrade):**
     - Mark `MM_DIR` as `Secure="yes"`.
     - Write `MMDir = [MM_DIR]` to `HKLM\SOFTWARE\WOW6432Node\mm-asio-dsd-bridge` during install.
     - Implement full precedence (`UI > CLI > Remembered Registry > Auto-Detect`):
       1. Before `AppSearch`: stash any CLI-supplied value (`SetProperty Id="SaveCmdLineMmDir" Value="[MM_DIR]" Sequence="first" Condition="MM_DIR"` into `CMDLINE_MM_DIR`).
       2. During `AppSearch`: `<RegistrySearch>` reads `HKLM\SOFTWARE\WOW6432Node\mm-asio-dsd-bridge\MMDir` into `MM_DIR` (restoring the exact portable or custom path automatically during uninstall, repair, and major upgrade).
       3. After `AppSearch` (before `CostFinalize`): restore `CMDLINE_MM_DIR` into `MM_DIR` if `CMDLINE_MM_DIR` is non-empty, else fall back to `DetectMediaMonkey`.
   - **Close-App & Lock Prevention Across Full Lifecycle (`WixToolset.Util.wixext`):**
     - Include `<util:CloseApplication Id="CloseMediaMonkey" Target="MediaMonkey.exe" PromptToContinue="yes" RebootPrompt="no" />` (and UI `ProcessGuardDlg` when `MM_RUNNING=1`) active during **install, modify, upgrade, AND uninstall** so `out_asio_bridge.dll` is never locked during file removal or replacement.
     - Pair with `TerminateStrayBridgeHosts` to guarantee zero pending-rename reboot prompts.
   - **Strict `NOT UPGRADINGPRODUCTCODE` Guards:**
     - Condition ALL destructive uninstall cleanup (`CleanupRuntimeAndOptionalConfig` and `<util:RemoveFolderEx>` for `%LOCALAPPDATA%\mm-asio-dsd-bridge`) on `REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE` so a `MajorUpgrade` never wipes `asio-bridge.json`, per-DAC profiles, `log_level`, or active diagnostic logs.
   - **Mixed-Bitness Component Layout (Single x64 MSI):**
     - `%ProgramFiles%\mm-asio-dsd-bridge\`: `asio-bridge-host64.exe`, `asio-bridge-host32.exe`, `mmAsioDsdBridge.mmip` (standalone backup).
     - `[MM_DIR]\Plugins\out_asio_bridge.dll` (placed directly in `Plugins\`, never a subfolder).
     - `[MM_DIR]\Scripts\mmAsioDsdBridge\`: `info.json`, `icon.svg`, `bridgeClient.js`, `init.js`, `actions_add.js` (with `<RemoveFolder>` so `<MM_DIR>\Scripts\mmAsioDsdBridge\` is removed cleanly on uninstall).
     - Registry (`HKLM\SOFTWARE\WOW6432Node\mm-asio-dsd-bridge`): `InstallDir` (`[INSTALLFOLDER]`), `MMDir` (`[MM_DIR]`), and `ConfigPath` (`%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json`).
   - **Public Secure Properties:** `MM_DIR`, `ACTIVE_ASIO_CLSID`, `DSD_MODE`, `BIT_ORDER`, `SILENCE_MS`, `WASAPI_MODE`, `SETTLE_MS`, `LOG_LEVEL` (default `Info`), `DELETE_CONFIG_ON_UNINSTALL` (default `0`).
   - **6-Page Interactive Setup Wizard:**
     1. MediaMonkey Location (auto-detected or remembered + Browse for portable installs)
     2. Process Guard (shown conditionally when `MM_RUNNING=1`, prompting to close MediaMonkey)
     3. Target ASIO Driver (enumerated dropdown + **Test / Probe** button + live status box)
     4. DSD Transport Profile (`Auto` vs `ForceDoP`, `Auto`/`LSB1`/`MSB1`, `SILENCE_MS` default `100`)
     5. Non-DSF Fallback (`WASAPI_MODE`: `Shared` default vs `Exclusive`, `SETTLE_MS` default `50`)
     6. Post-Install Summary (reminding the user to select **ASIO DSD Bridge** in Output Plug-ins, disable **Crossfade** and **Remove Silence**, and noting that logs live under `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\`).
   - **Maintenance / Uninstall Dialog:** Include an unchecked-by-default checkbox for *"Also remove saved ASIO driver profiles (`asio-bridge.json`)"* bound to `DELETE_CONFIG_ON_UNINSTALL`.

3. **Automated Installer, Upgrade & Clean Uninstall Verification (`tests/installer/verify_msi.ps1`):**
   - **Test 1 — Silent Portable Install:** Run `msiexec /i mm-asio-dsd-bridge.msi /qn /l*v install.log MM_DIR="C:\Temp\MockMM" ACTIVE_ASIO_CLSID="{11111111-1111-1111-1111-111111111111}" DSD_MODE="Auto" WASAPI_MODE="Shared"`. Assert exit code `0`, `out_asio_bridge.dll` directly in `C:\Temp\MockMM\Plugins\`, JS addon in `C:\Temp\MockMM\Scripts\mmAsioDsdBridge\`, `asio-bridge-host64.exe` in `%ProgramFiles%\mm-asio-dsd-bridge\`, `MMDir` + `InstallDir` in `HKLM\SOFTWARE\WOW6432Node\mm-asio-dsd-bridge`, `Authenticated Users` Modify ACL on `asio-bridge.json` (with `"log_level": "Info"`), and custom action log entries present in `install.log`.
   - **Test 2 — Major Upgrade Preservation (`NOT UPGRADINGPRODUCTCODE`):** Seed a second DAC profile and `"log_level": "Debug"` in `asio-bridge.json`, plus dummy `%LOCALAPPDATA%\mm-asio-dsd-bridge\session.json` and `%LOCALAPPDATA%\mm-asio-dsd-bridge\logs\plugin.log`. Run a higher-version MSI without passing `MM_DIR`. Assert `MM_DIR` was remembered from Registry, binaries updated in `C:\Temp\MockMM\`, and the second DAC profile, `log_level`, and `logs\plugin.log` survived intact.
   - **Test 3 — Default Uninstall (Portable Remember Property + Runtime/Log Cleanup):** Run `msiexec /x mm-asio-dsd-bridge.msi /qn /l*v uninstall_default.log` (**without** passing `MM_DIR`). Assert exit code `0`, zero reboot pending, `C:\Temp\MockMM\Plugins\out_asio_bridge.dll` removed, `C:\Temp\MockMM\Scripts\mmAsioDsdBridge\` removed, `%ProgramFiles%\mm-asio-dsd-bridge\` removed, `HKLM\SOFTWARE\WOW6432Node\mm-asio-dsd-bridge` removed, `%LOCALAPPDATA%\mm-asio-dsd-bridge\` (including `session.json` and `logs\plugin.log`) completely removed, zero running `asio-bridge-host*.exe` processes, AND `%ProgramData%\mm-asio-dsd-bridge\asio-bridge.json` **preserved**.
   - **Test 4 — Reinstall & Full-Wipe Uninstall:** Reinstall with `/qn` (confirming saved `asio-bridge.json`, `log_level`, and second DAC profile are preserved and reloaded), then uninstall with `DELETE_CONFIG_ON_UNINSTALL=1`. Assert `%ProgramData%\mm-asio-dsd-bridge\` is completely removed with zero leftover files or registry keys anywhere on disk.

### Verification Gate
- Build `mm_asio_bridge_ca.dll` and `mm-asio-dsd-bridge.msi` cleanly via CMake + WiX v5 (pulling x86 `out_asio_bridge.dll` and `asio-bridge-host32.exe` from `x86-release` alongside x64 `asio-bridge-host64.exe`).
- Pass Catch2 unit tests for custom action helpers (`DetectMediaMonkey`, `ValidateMediaMonkeyDir`, config merge preserving `log_level` on upgrade/reinstall, and `NOT UPGRADINGPRODUCTCODE` cleanup gating).
- Provide exact VM / Windows Sandbox commands to execute `tests/installer/verify_msi.ps1`.
