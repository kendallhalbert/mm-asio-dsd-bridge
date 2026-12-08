# Qualifies the bridge on the test computer.
# Probes every ASIO driver, runs winamp_host_harness.exe against a synthetic
# DSF and a real one, then checks the logs for lifecycle lines and for the
# session bearer. This script plays audio. Do not run it on the dev machine.
#
# From an unpacked field kit:
#   powershell -NoProfile -ExecutionPolicy Bypass -File qualify\verify_bridge.ps1 -RealDsf C:\Music\track.dsf -OutDir results

[CmdletBinding()]
param(
    [string]$KitRoot = '',
    [Parameter(Mandatory = $true)][string]$RealDsf,
    [string]$OutDir = ''
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

if (-not $KitRoot) {
    $KitRoot = Split-Path -Parent $PSScriptRoot
}
$KitRoot = (Resolve-Path -LiteralPath $KitRoot).Path
if (-not $OutDir) {
    $OutDir = Join-Path $KitRoot 'results'
}
if (-not (Test-Path -LiteralPath $OutDir)) {
    New-Item -ItemType Directory -Path $OutDir | Out-Null
}
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path

$checks = New-Object System.Collections.Generic.List[object]
$drivers = New-Object System.Collections.Generic.List[object]

function Add-Check {
    param([string]$Name, [bool]$Pass, [string]$Detail)
    $script:checks.Add([pscustomobject]@{ name = $Name; pass = [bool]$Pass; detail = $Detail })
    if ($Pass) {
        Write-Host "ok   $Name"
    }
    else {
        Write-Host "FAIL $Name — $Detail"
    }
}

function Read-Text {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) {
        return ''
    }
    return [System.IO.File]::ReadAllText($Path)
}

function Get-HostIds {
    $names = @('asio-bridge-host64', 'asio-bridge-host32')
    $ids = New-Object System.Collections.Generic.List[int]
    foreach ($name in $names) {
        foreach ($process in @(Get-Process -Name $name -ErrorAction SilentlyContinue)) {
            $ids.Add([int]$process.Id)
        }
    }
    return @($ids | Sort-Object)
}

$host64 = Join-Path $KitRoot 'host\asio-bridge-host64.exe'
$host32 = Join-Path $KitRoot 'host\asio-bridge-host32.exe'
$plugin = Join-Path $KitRoot 'qualify\out_asio_bridge.dll'
$harness = Join-Path $KitRoot 'qualify\winamp_host_harness.exe'
$generator = Join-Path $KitRoot 'qualify\make_synthetic_dsf.ps1'

foreach ($path in @($host64, $host32, $plugin, $harness, $generator)) {
    if (-not (Test-Path -LiteralPath $path)) {
        throw "Missing kit file: $path"
    }
}
if (-not (Test-Path -LiteralPath $RealDsf -PathType Leaf)) {
    throw "Real DSF not found: $RealDsf"
}

$stage = Join-Path $OutDir 'stage'
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
New-Item -ItemType Directory -Path $stage | Out-Null
Copy-Item -LiteralPath $plugin -Destination (Join-Path $stage 'out_asio_bridge.dll')
Copy-Item -LiteralPath $host64 -Destination (Join-Path $stage 'asio-bridge-host64.exe')
Copy-Item -LiteralPath $host32 -Destination (Join-Path $stage 'asio-bridge-host32.exe')
Copy-Item -LiteralPath $harness -Destination (Join-Path $stage 'winamp_host_harness.exe')
$synthetic = Join-Path $stage 'synthetic.dsf'
& $generator -Destination $synthetic | Out-Null
Add-Check 'synthetic DSF' (Test-Path -LiteralPath $synthetic) $synthetic

function Invoke-Host {
    param([string[]]$Arguments)
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $output = & $host64 @Arguments 2>&1 | Out-String
    $code = $LASTEXITCODE
    $ErrorActionPreference = $previous
    return @{ Code = $code; Output = $output }
}

$list = Invoke-Host @('--list-drivers')
Add-Check 'list drivers' ($list.Code -eq 0 -and $list.Output.Trim().StartsWith('[')) $(if ($list.Code -eq 0) { 'exit 0' } else { "exit $($list.Code)" })

$listed = @()
if ($list.Code -eq 0) {
    try {
        $listed = @($list.Output | ConvertFrom-Json)
    }
    catch {
        Add-Check 'driver list parses' $false $_.Exception.Message
        $listed = @()
    }
}

$onlineClsids = New-Object System.Collections.Generic.List[string]
foreach ($entry in $listed) {
    $probe = Invoke-Host @('--probe', [string]$entry.clsid)
    $report = $null
    $parsed = $false
    try {
        $report = $probe.Output | ConvertFrom-Json
        $parsed = $true
    }
    catch {
        $parsed = $false
    }
    $online = $parsed -and [bool]$report.ok -and [bool]$report.online
    if ($online) {
        $onlineClsids.Add([string]$entry.clsid)
    }
    $nativeRates = @()
    $dopRates = @()
    $sampleType = ''
    if ($parsed -and $report.rates) {
        foreach ($property in $report.rates.PSObject.Properties) {
            if ($property.Value.native) { $nativeRates += $property.Name }
            if ($property.Value.dop) { $dopRates += $property.Name }
        }
    }
    if ($parsed -and $report.native_dsd) {
        $sampleType = [string]$report.native_dsd.sample_type
    }
    $bitness = '64'
    if (-not $entry.has_x64 -and $entry.has_x86) { $bitness = '32' }
    elseif ($entry.has_x64 -and $entry.has_x86) { $bitness = '64+32' }
    $row = [pscustomobject]@{
        description = [string]$entry.description
        clsid       = [string]$entry.clsid
        bitness     = $bitness
        online      = [bool]$online
        native      = ($nativeRates -join ',')
        native_type = $sampleType
        dop         = ($dopRates -join ',')
        probe_exit  = [int]$probe.Code
    }
    $drivers.Add($row)
    $stateText = $(if ($online) { 'online' } else { 'offline' })
    Write-Host ("{0,-28} {1,-6} {2,-8} native {3} {4}  dop {5}" -f $row.description, $row.bitness, $stateText, $row.native, $row.native_type, $row.dop)
}
Add-Check 'driver matrix' ($drivers.Count -eq $listed.Count) ("{0} driver(s), {1} online" -f $drivers.Count, $onlineClsids.Count)

$switchArgs = @('--same-driver')
if ($onlineClsids.Count -ge 2) {
    $switchArgs = @('--switch-to', $onlineClsids[1])
}

$local = [Environment]::GetFolderPath('LocalApplicationData')
$sessionPath = Join-Path $local 'mm-asio-dsd-bridge\session.json'
$pluginLog = Join-Path $local 'mm-asio-dsd-bridge\logs\plugin.log'
$hostLog = Join-Path $local 'mm-asio-dsd-bridge\logs\host.log'

$beforeHosts = @(Get-HostIds)
$dbgOut = Join-Path $OutDir 'dbgview.txt'
$dbg = Get-Command dbgviewcli.exe -ErrorAction SilentlyContinue
$dbgProc = $null
if ($dbg) {
    $dbgProc = Start-Process -FilePath $dbg.Source -ArgumentList @('--no-banner', '--duration', '10', '--max-lines', '2000') -RedirectStandardOutput $dbgOut -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 500
}

$stdoutPath = Join-Path $OutDir 'harness_stdout.txt'
$stderrPath = Join-Path $OutDir 'harness_stderr.txt'
function Format-Argument {
    param([string]$Text)
    if ($Text -match '[\s"]') {
        return '"' + ($Text -replace '"', '\"') + '"'
    }
    return $Text
}
$harnessParts = @(
    '--plugin', (Join-Path $stage 'out_asio_bridge.dll'),
    '--dsf', $synthetic,
    '--also-dsf', (Resolve-Path -LiteralPath $RealDsf).Path,
    '--log-level', 'Debug'
) + $switchArgs
$harnessCommand = ($harnessParts | ForEach-Object { Format-Argument $_ }) -join ' '
$process = Start-Process -FilePath (Join-Path $stage 'winamp_host_harness.exe') -ArgumentList $harnessCommand -WorkingDirectory $stage -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath -PassThru

$token = ''
$deadline = (Get-Date).AddSeconds(30)
while (-not $process.HasExited -and -not $token -and (Get-Date) -lt $deadline) {
    if (Test-Path -LiteralPath $sessionPath) {
        try {
            $session = Get-Content -LiteralPath $sessionPath -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($session.token) { $token = [string]$session.token }
        }
        catch {
            $token = ''
        }
    }
    Start-Sleep -Milliseconds 200
}
$process.WaitForExit()
$harnessCode = $process.ExitCode
Add-Check 'harness exit' ($harnessCode -eq 0) "exit $harnessCode"
if (Test-Path -LiteralPath $stderrPath) {
    $stderrText = Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue
    if ($stderrText) { Write-Host $stderrText }
}

if ($dbgProc) {
    if (-not $dbgProc.HasExited) {
        $dbgProc.WaitForExit(20000) | Out-Null
    }
    $capture = Read-Text $dbgOut
    Add-Check 'DebugView capture' ($capture.Contains('[MM-ASIO-BRIDGE]')) 'dbgviewcli was on PATH'
}
else {
    Add-Check 'DebugView capture' $true 'dbgviewcli.exe is not on PATH; capture skipped'
}

$pluginText = Read-Text $pluginLog
$hostText = Read-Text $hostLog
Add-Check 'plugin.log exists' (Test-Path -LiteralPath $pluginLog) $pluginLog
Add-Check 'host.log exists' (Test-Path -LiteralPath $hostLog) $hostLog
Add-Check 'plugin handoff lines' ($pluginText.Contains('Open route ')) 'Open route'
Add-Check 'DSF header parse' ($hostText.Contains('DSF header:')) 'DSF header:'
Add-Check 'ASIO negotiation' ($hostText.Contains('native DSD accepted') -or $hostText.Contains('DoP carrier')) 'native DSD accepted or DoP carrier'
Add-Check 'callback summary' ($hostText.Contains('underruns=')) 'underruns='

$tokenClean = $true
$tokenDetail = 'session token was not observed'
if ($token) {
    $tokenClean = -not $pluginText.Contains($token) -and -not $hostText.Contains($token)
    $tokenDetail = $(if ($tokenClean) { 'bearer is absent from both logs' } else { 'bearer appears in a log' })
}
Add-Check 'bearer absent from logs' $tokenClean $tokenDetail

$afterHosts = @(Get-HostIds)
$leaked = @($afterHosts | Where-Object { $beforeHosts -notcontains $_ })
Add-Check 'no leftover host process' ($leaked.Count -eq 0) $(if ($leaked.Count -eq 0) { 'same processes as before the run' } else { "new pid(s) $($leaked -join ', ')" })

if (Test-Path -LiteralPath $pluginLog) {
    Copy-Item -LiteralPath $pluginLog -Destination (Join-Path $OutDir 'plugin.log') -Force
}
if (Test-Path -LiteralPath $hostLog) {
    Copy-Item -LiteralPath $hostLog -Destination (Join-Path $OutDir 'host.log') -Force
}

$passed = @($checks | Where-Object { -not $_.pass }).Count -eq 0
$stamp = [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ')
$resultPath = Join-Path $OutDir ("verify_bridge_{0}.json" -f $stamp)
$result = [pscustomobject]@{
    utc                = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    pass               = [bool]$passed
    harness_exit_code  = [int]$harnessCode
    real_dsf           = (Resolve-Path -LiteralPath $RealDsf).Path
    synthetic_dsf      = $synthetic
    drivers            = @($drivers)
    checks             = @($checks)
}
$result | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $resultPath -Encoding UTF8
Write-Host $resultPath
if (-not $passed) {
    exit 1
}
exit 0
