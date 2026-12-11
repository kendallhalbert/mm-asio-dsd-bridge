# Disposable VM or Windows Sandbox only. Do not run this on a machine that has
# MediaMonkey or an existing %ProgramData%\mm-asio-dsd-bridge.
#
# Build both packages on the dev machine first (this script does not build them):
#   cmake --build --preset x86-release
#   cmake --build --preset x64-release --target mm_installer
#
# From an elevated 64-bit PowerShell in the VM, with the built tree copied over:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\verify_msi.ps1 `
#     -Msi out\build\x64-release\installer\mm-asio-dsd-bridge.msi `
#     -UpgradeMsi out\build\x64-release\installer\upgrade\mm-asio-dsd-bridge.msi `
#     -LogDirectory docs\field_results
#
# The four test logs are install.log, upgrade.log, uninstall_default.log, and
# uninstall_wipe.log. bitness.log is the 64-bit mock refusal. reinstall.log is
# the install that follows the default uninstall. Other Windows accounts' logs
# are not removed; this script runs as the only account in the VM.

param(
    [string] $Msi = (Join-Path $PSScriptRoot "..\..\out\build\x64-release\installer\mm-asio-dsd-bridge.msi"),
    [string] $UpgradeMsi = (Join-Path $PSScriptRoot "..\..\out\build\x64-release\installer\upgrade\mm-asio-dsd-bridge.msi"),
    [string] $LogDirectory = (Join-Path $PSScriptRoot "..\..\docs\field_results")
)

$ErrorActionPreference = "Stop"
if (-not [Environment]::Is64BitProcess) {
    throw "Run this script from 64-bit Windows PowerShell so Program Files and the registry view are the 64-bit ones."
}
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Run this script from an elevated PowerShell window."
}

function Test-MediaMonkeyUninstall {
    $roots = @(
        "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall",
        "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall",
        "HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall"
    )
    foreach ($root in $roots) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        foreach ($name in (Get-ChildItem -LiteralPath $root -ErrorAction SilentlyContinue | Select-Object -ExpandProperty PSChildName)) {
            $display = (Get-ItemProperty -LiteralPath (Join-Path $root $name) -ErrorAction SilentlyContinue).DisplayName
            if ($display -and $display -like "*MediaMonkey*") {
                throw "A MediaMonkey uninstall entry is present ($display). This script only runs in a VM or Windows Sandbox."
            }
        }
    }
}

$programData = Join-Path $env:ProgramData "mm-asio-dsd-bridge"
if (Test-Path -LiteralPath $programData) {
    throw "$programData already exists. This script will not touch a real configuration."
}
Test-MediaMonkeyUninstall

if (-not (Test-Path -LiteralPath $Msi)) { throw "MSI not found: $Msi" }
if (-not (Test-Path -LiteralPath $UpgradeMsi)) { throw "Upgrade MSI not found: $UpgradeMsi" }
$msiPath = (Resolve-Path -LiteralPath $Msi).Path
$upgradePath = (Resolve-Path -LiteralPath $UpgradeMsi).Path
New-Item -ItemType Directory -Force -Path $LogDirectory | Out-Null
$LogDirectory = (Resolve-Path -LiteralPath $LogDirectory).Path

$programFiles = $env:ProgramW6432
if (-not $programFiles) { $programFiles = $env:ProgramFiles }
$installDir = Join-Path $programFiles "mm-asio-dsd-bridge"
$mock = "C:\Temp\MockMM"
$mock64 = "C:\Temp\MockMM64"
$configPath = Join-Path $programData "asio-bridge.json"
$registry = "HKLM:\SOFTWARE\WOW6432Node\mm-asio-dsd-bridge"
$userRuntime = Join-Path $env:LOCALAPPDATA "mm-asio-dsd-bridge"
$pluginLog = Join-Path $userRuntime "logs\plugin.log"
$fakeClsid = "{11111111-1111-1111-1111-111111111111}"
$secondClsid = "{22222222-2222-2222-2222-222222222222}"
$product02 = "{9B57C8C8-3056-4A7D-9C5C-1436476D24F4}"

function New-MockPe([string] $Path, [uint16] $Machine) {
    $bytes = New-Object byte[] 128
    $bytes[0] = 0x4D
    $bytes[1] = 0x5A
    $bytes[0x3C] = 0x40
    $bytes[0x40] = 0x50
    $bytes[0x41] = 0x45
    $bytes[0x44] = [byte]($Machine -band 0xFF)
    $bytes[0x45] = [byte](($Machine -shr 8) -band 0xFF)
    $parent = Split-Path -Parent $Path
    New-Item -ItemType Directory -Force -Path $parent | Out-Null
    [System.IO.File]::WriteAllBytes($Path, $bytes)
}

function New-MockMediaMonkey([string] $Root, [uint16] $Machine) {
    if (Test-Path -LiteralPath $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
    New-MockPe (Join-Path $Root "MediaMonkey.exe") $Machine
    New-MockPe (Join-Path $Root "MediaMonkeyEngine.exe") $Machine
    New-Item -ItemType Directory -Force -Path (Join-Path $Root "Plugins") | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $Root "Scripts") | Out-Null
}

function Invoke-Msi([string] $Arguments, [string] $LogName) {
    $log = Join-Path $LogDirectory $LogName
    if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force }
    $process = Start-Process -FilePath "$env:SystemRoot\System32\msiexec.exe" -ArgumentList "$Arguments /l*v `"$log`"" -Wait -PassThru
    return [pscustomobject]@{ ExitCode = $process.ExitCode; Log = $log }
}

function Assert-NoReboot([int] $ExitCode, [string] $Label) {
    if ($ExitCode -eq 3010 -or $ExitCode -eq 1641) { throw "$Label requested a reboot ($ExitCode)" }
    if ($ExitCode -ne 0) { throw "$Label exit code $ExitCode" }
    $pending = Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager" -Name PendingFileRenameOperations -ErrorAction SilentlyContinue
    if ($pending -and ($pending.PendingFileRenameOperations -match "out_asio_bridge|asio-bridge-host|mmAsioDsdBridge")) {
        throw "$Label left a pending file rename"
    }
}

function Read-Config {
    return (Get-Content -LiteralPath $configPath -Raw | ConvertFrom-Json)
}

function Assert-ModifyAce([string] $Path) {
    $acl = Get-Acl -LiteralPath $Path
    $sid = [System.Security.Principal.SecurityIdentifier]::new("S-1-5-11")
    $modify = [System.Security.AccessControl.FileSystemRights]::Modify
    $found = $false
    foreach ($ace in $acl.Access) {
        $identity = $ace.IdentityReference
        $matches = $false
        if ($identity -is [System.Security.Principal.SecurityIdentifier]) {
            $matches = $identity.Value -eq $sid.Value
        } else {
            try {
                $matches = $identity.Translate([System.Security.Principal.SecurityIdentifier]).Value -eq $sid.Value
            } catch {
                $matches = $false
            }
        }
        if ($matches -and (($ace.FileSystemRights -band $modify) -eq $modify)) {
            $found = $true
        }
    }
    if (-not $found) { throw "Authenticated Users does not have Modify on $Path" }
}

Write-Host "Refusing a 64-bit MediaMonkey"
New-MockMediaMonkey $mock64 0x8664
$bitness = Invoke-Msi "/i `"$msiPath`" /qn MM_DIR=`"$mock64`" ACTIVE_ASIO_CLSID=`"$fakeClsid`"" "bitness.log"
if ($bitness.ExitCode -eq 0) { throw "64-bit MediaMonkey was accepted" }
$bitnessText = Get-Content -LiteralPath $bitness.Log -Raw
if ($bitnessText -notmatch [regex]::Escape("This MediaMonkey is not a 32-bit build; the ASIO DSD Bridge plugin cannot load in it.")) {
    throw "bitness.log does not contain the 32-bit refusal"
}
if (Test-Path -LiteralPath $programData) { throw "The refused install wrote $programData" }

Write-Host "Test 1 silent portable install"
New-MockMediaMonkey $mock 0x014C
$install = Invoke-Msi "/i `"$msiPath`" /qn MM_DIR=`"$mock`" ACTIVE_ASIO_CLSID=`"$fakeClsid`" DSD_MODE=`"Auto`" WASAPI_MODE=`"Shared`"" "install.log"
Assert-NoReboot $install.ExitCode "Test 1"
$plugin = Join-Path $mock "Plugins\out_asio_bridge.dll"
if (-not (Test-Path -LiteralPath $plugin)) { throw "Plugin is not directly in Plugins" }
foreach ($name in @("info.json", "icon.svg", "bridgeClient.js", "init.js", "actions_add.js", "skin\icon\asioDsdBridge.svg")) {
    $file = Join-Path $mock "Scripts\mmAsioDsdBridge\$name"
    if (-not (Test-Path -LiteralPath $file)) { throw "Addon file missing: $file" }
}
if (-not (Test-Path -LiteralPath (Join-Path $installDir "asio-bridge-host64.exe"))) { throw "host64 was not installed" }
if (-not (Test-Path -LiteralPath (Join-Path $installDir "asio-bridge-host32.exe"))) { throw "host32 was not installed" }
if (-not (Test-Path -LiteralPath (Join-Path $installDir "mmAsioDsdBridge.mmip"))) { throw "mmip was not installed" }
$reg = Get-ItemProperty -LiteralPath $registry
if ($reg.MMDir.TrimEnd('\') -ne $mock) { throw "MMDir was not remembered: $($reg.MMDir)" }
if ($reg.InstallDir.TrimEnd('\') -ne $installDir) { throw "InstallDir is $($reg.InstallDir)" }
$cfg = Read-Config
if ($cfg.log_level -ne "Info") { throw "log_level is $($cfg.log_level)" }
if ($cfg.active_driver_clsid -ne $fakeClsid) { throw "active driver is $($cfg.active_driver_clsid)" }
if ($cfg.wasapi_device_id) { throw "wasapi_device_id was set by the installer" }
Assert-ModifyAce $configPath
$installText = Get-Content -LiteralPath $install.Log -Raw
if ($installText -notmatch "mm-asio-bridge:") { throw "install.log has no custom action diagnostics" }
if ($installText -notmatch "WriteBridgeConfigAndAcls") { throw "install.log did not run WriteBridgeConfigAndAcls" }

Write-Host "Test 2 major upgrade preserves profiles and logs"
$utf8 = New-Object System.Text.UTF8Encoding $false
$seed = @"
{
  "schema_version": 1,
  "active_driver_clsid": "$fakeClsid",
  "wasapi_mode": "Exclusive",
  "wasapi_device_id": "{0.0.0.00000000}.{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",
  "settle_ms": 40,
  "log_level": "Debug",
  "drivers": {
    "$fakeClsid": { "dsd_mode": "Auto", "bit_order": "Auto", "silence_ms": 100 },
    "$secondClsid": { "dsd_mode": "ForceDoP", "bit_order": "MSB1", "silence_ms": 250 }
  }
}
"@
[System.IO.File]::WriteAllText($configPath, $seed.Trim() + "`n", $utf8)
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $pluginLog) | Out-Null
[System.IO.File]::WriteAllText((Join-Path $userRuntime "session.json"), '{"port":1,"token":"aabb","pid":1}', $utf8)
[System.IO.File]::WriteAllText($pluginLog, "keep-me", $utf8)
$upgrade = Invoke-Msi "/i `"$upgradePath`" /qn" "upgrade.log"
Assert-NoReboot $upgrade.ExitCode "Test 2"
$reg = Get-ItemProperty -LiteralPath $registry
if ($reg.MMDir.TrimEnd('\') -ne $mock) { throw "Upgrade did not remember MMDir: $($reg.MMDir)" }
if (-not (Test-Path -LiteralPath $plugin)) { throw "Upgrade removed the plugin" }
$upgraded = Read-Config
if ($upgraded.log_level -ne "Debug") { throw "Upgrade changed log_level to $($upgraded.log_level)" }
$second = $upgraded.drivers.($secondClsid)
if (-not $second -or [int]$second.silence_ms -ne 250) { throw "Upgrade dropped the second driver profile" }
if ($upgraded.wasapi_device_id -ne "{0.0.0.00000000}.{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}") { throw "Upgrade cleared wasapi_device_id" }
if ((Get-Content -LiteralPath $pluginLog -Raw) -ne "keep-me") { throw "Upgrade changed plugin.log" }
$versionKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\$product02"
$display = (Get-ItemProperty -LiteralPath $versionKey -ErrorAction SilentlyContinue).DisplayVersion
if ($display -ne "1.0.0.0") { throw "Upgraded display version is $display" }

Write-Host "Test 3 default uninstall keeps asio-bridge.json and removes this account's runtime"
$remove = Invoke-Msi "/x `"$upgradePath`" /qn" "uninstall_default.log"
Assert-NoReboot $remove.ExitCode "Test 3"
if (Test-Path -LiteralPath $plugin) { throw "Plugin was not removed" }
if (Test-Path -LiteralPath (Join-Path $mock "Scripts\mmAsioDsdBridge")) { throw "Addon folder was not removed" }
if (Test-Path -LiteralPath $installDir) { throw "Program Files folder was not removed" }
if (Test-Path -LiteralPath $registry) { throw "Registry key was not removed" }
if (Test-Path -LiteralPath $userRuntime) { throw "User runtime folder was not removed" }
if (Get-Process -Name "asio-bridge-host64", "asio-bridge-host32" -ErrorAction SilentlyContinue) { throw "A bridge host is still running" }
if (-not (Test-Path -LiteralPath $configPath)) { throw "Default uninstall removed asio-bridge.json" }
if ((Read-Config).log_level -ne "Debug") { throw "Default uninstall changed asio-bridge.json" }

Write-Host "Test 4 reinstall keeps the saved profiles, then a full wipe removes them"
$reinstall = Invoke-Msi "/i `"$upgradePath`" /qn MM_DIR=`"$mock`"" "reinstall.log"
Assert-NoReboot $reinstall.ExitCode "Test 4 reinstall"
$again = Read-Config
if ($again.log_level -ne "Debug") { throw "Reinstall changed log_level to $($again.log_level)" }
if (-not $again.drivers.($secondClsid)) { throw "Reinstall dropped the second driver profile" }
$wipe = Invoke-Msi "/x `"$upgradePath`" /qn DELETE_CONFIG_ON_UNINSTALL=1" "uninstall_wipe.log"
Assert-NoReboot $wipe.ExitCode "Test 4 uninstall"
if (Test-Path -LiteralPath $programData) { throw "Full wipe left $programData" }
if (Test-Path -LiteralPath $registry) { throw "Full wipe left the registry key" }
if (Test-Path -LiteralPath $installDir) { throw "Full wipe left Program Files" }
if (Test-Path -LiteralPath (Join-Path $mock "Plugins\out_asio_bridge.dll")) { throw "Full wipe left the plugin" }
Write-Host "verify_msi passed"
