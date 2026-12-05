<#
.SYNOPSIS
    Tests tools/mm_probe/merge_probe_logs.ps1 against synthetic logs.
    Exits 0 when every check passes, 1 otherwise.
#>
[CmdletBinding()]
param(
    [string]$RepoRoot = ''
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

if (-not $RepoRoot) {
    $RepoRoot = Split-Path -Parent $PSScriptRoot
}

$script = Join-Path $RepoRoot 'tools\mm_probe\merge_probe_logs.ps1'
$shell = (Get-Process -Id $PID).Path
$failures = New-Object System.Collections.Generic.List[string]

function Check {
    param([bool]$Condition, [string]$Message)
    if ($Condition) {
        Write-Host "ok   - $Message"
    }
    else {
        Write-Host "FAIL - $Message"
        $failures.Add($Message)
    }
}

# Runs the merge script in a child process, as a user would, and returns its exit code.
function Invoke-Merge {
    param([string[]]$Arguments, [string]$WorkingDirectory)
    $all = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script) + $Arguments
    Push-Location -LiteralPath $WorkingDirectory
    try {
        $previous = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        $null = & $shell @all 2>&1
        $code = $LASTEXITCODE
        $ErrorActionPreference = $previous
        return $code
    }
    finally {
        Pop-Location
    }
}

$utf8 = New-Object System.Text.UTF8Encoding($false)
$utf16 = New-Object System.Text.UnicodeEncoding($false, $true)  # little-endian with a byte order mark

$root = Join-Path ([System.IO.Path]::GetTempPath()) ("mmb-merge-test-" + $PID)
if (Test-Path -LiteralPath $root) {
    Remove-Item -LiteralPath $root -Recurse -Force
}
New-Item -ItemType Directory -Path $root | Out-Null

try {
    $pluginLog = Join-Path $root 'probe_out.log'
    $addonLog = Join-Path $root 'probe_addon.log'
    $merged = Join-Path $root 'merged\probe_merged.log'

    # The archive holds the older lines; the live file continues it.
    [System.IO.File]::WriteAllText($pluginLog + '.1', (@(
                '2026-12-05T18:00:00.100Z [INFO] [10:20] [probe] Init host="C:\MM\MediaMonkey.exe" pointer_bits=32'
                '2026-12-05T18:00:01.500Z [INFO] [10:20] [probe] Open samplerate=44100 numchannels=2 bitspersamp=16 bufferlenms=0 prebufferms=0 -> 500'
            ) -join "`r`n") + "`r`n", $utf8)
    [System.IO.File]::WriteAllText($pluginLog, (@(
                '2026-12-05T18:00:01.500Z [INFO] [10:20] [probe] Write (first after Open/Flush) len=8192 -> 0'
                '2026-12-05T18:00:31.000Z [INFO] [10:20] [probe] Close was_open=1 session_written_bytes=5292000'
                'a continuation line without a timestamp'
                ''
                '2026-12-05T18:00:31.020Z [INFO] [10:20] [probe] Open samplerate=88200 numchannels=2 bitspersamp=24 bufferlenms=0 prebufferms=0 -> 500'
            ) -join "`r`n") + "`r`n", $utf8)
    $addonLines = @(
        '2026-12-05T18:00:01.480Z [addon] state=play current="D:\Music\A1.flac" next="D:\M{U}sik\D1.dsf" position_ms=0 playing=true paused=false'
        '2026-12-05T18:00:01.500Z [addon] state=trackChanged current="D:\Music\A1.flac" next="D:\M{U}sik\D1.dsf" position_ms=0 playing=true paused=false'
        '2026-12-05T18:00:31.010Z [addon] state=trackChanged current="D:\M{U}sik\D1.dsf" next="" position_ms=0 playing=true paused=false'
    )
    [System.IO.File]::WriteAllText($addonLog, ($addonLines -join "`r`n") + "`r`n", $utf8)

    $expected = @(
        '2026-12-05T18:00:00.100Z OUT    [INFO] [10:20] [probe] Init host="C:\MM\MediaMonkey.exe" pointer_bits=32'
        '2026-12-05T18:00:01.480Z ADDON  state=play current="D:\Music\A1.flac" next="D:\M{U}sik\D1.dsf" position_ms=0 playing=true paused=false'
        # Same millisecond: addon first, then the plug-in lines in write order (archive before live file).
        '2026-12-05T18:00:01.500Z ADDON  state=trackChanged current="D:\Music\A1.flac" next="D:\M{U}sik\D1.dsf" position_ms=0 playing=true paused=false'
        '2026-12-05T18:00:01.500Z OUT    [INFO] [10:20] [probe] Open samplerate=44100 numchannels=2 bitspersamp=16 bufferlenms=0 prebufferms=0 -> 500'
        '2026-12-05T18:00:01.500Z OUT    [INFO] [10:20] [probe] Write (first after Open/Flush) len=8192 -> 0'
        '2026-12-05T18:00:31.000Z OUT    [INFO] [10:20] [probe] Close was_open=1 session_written_bytes=5292000 | a continuation line without a timestamp'
        '2026-12-05T18:00:31.010Z ADDON  state=trackChanged current="D:\M{U}sik\D1.dsf" next="" position_ms=0 playing=true paused=false'
        '2026-12-05T18:00:31.020Z OUT    [INFO] [10:20] [probe] Open samplerate=88200 numchannels=2 bitspersamp=24 bufferlenms=0 prebufferms=0 -> 500'
    )

    # {U} stands for U+00FC. This file stays ASCII because Windows PowerShell 5.1
    # reads a script without a byte order mark in the ANSI code page.
    $umlaut = [string][char]0x00FC
    $addonLines = @($addonLines | ForEach-Object { $_.Replace('{U}', $umlaut) })
    $expected = @($expected | ForEach-Object { $_.Replace('{U}', $umlaut) })

    foreach ($case in @(
            @{ Name = 'UTF-8 addon log'; Encoding = $utf8 },
            @{ Name = 'UTF-16 addon log with byte order mark'; Encoding = $utf16 }
        )) {
        $bytes = $case.Encoding.GetPreamble() + $case.Encoding.GetBytes(($addonLines -join "`r`n") + "`r`n")
        [System.IO.File]::WriteAllBytes($addonLog, $bytes)
        if (Test-Path -LiteralPath (Split-Path -Parent $merged)) {
            Remove-Item -LiteralPath (Split-Path -Parent $merged) -Recurse -Force
        }

        $code = Invoke-Merge -Arguments @('-PluginLog', $pluginLog, '-AddonLog', $addonLog, '-Output', $merged) -WorkingDirectory $root
        Check ($code -eq 0) "$($case.Name): merge exits 0"
        Check (Test-Path -LiteralPath $merged) "$($case.Name): output file is created, with its directory"
        if (Test-Path -LiteralPath $merged) {
            $lines = [System.IO.File]::ReadAllLines($merged, $utf8)
            $header = @($lines | Where-Object { $_.StartsWith('#') })
            $body = @($lines | Where-Object { -not $_.StartsWith('#') })
            Check ($header.Count -ge 4) "$($case.Name): header is present"
            Check (@($header | Where-Object { $_ -match '^# OUT\s+: 5 line\(s\)' }).Count -eq 1) "$($case.Name): header counts 5 plug-in lines"
            Check (@($header | Where-Object { $_ -match '^# ADDON\s+: 3 line\(s\)' }).Count -eq 1) "$($case.Name): header counts 3 addon lines"
            Check ($body.Count -eq $expected.Count) "$($case.Name): $($expected.Count) merged lines (found $($body.Count))"
            $same = ($body.Count -eq $expected.Count)
            for ($index = 0; $same -and $index -lt $expected.Count; $index++) {
                if ($body[$index] -cne $expected[$index]) {
                    $same = $false
                    Write-Host ("  line {0}:`n    expected: {1}`n    found   : {2}" -f $index, $expected[$index], $body[$index])
                }
            }
            Check $same "$($case.Name): lines are in time order with the expected text"
            $rawBytes = [System.IO.File]::ReadAllBytes($merged)
            Check (-not ($rawBytes[0] -eq 0xEF -and $rawBytes[1] -eq 0xBB)) "$($case.Name): output is UTF-8 without a byte order mark"
        }
    }

    # A relative -Output is relative to the PowerShell location.
    $code = Invoke-Merge -Arguments @('-PluginLog', $pluginLog, '-AddonLog', $addonLog, '-Output', 'relative.log') -WorkingDirectory $root
    Check (($code -eq 0) -and (Test-Path -LiteralPath (Join-Path $root 'relative.log'))) 'a relative output path lands in the current directory'

    # The source logs are never modified.
    Check ((Get-Item -LiteralPath $pluginLog).Length -gt 0 -and (Test-Path -LiteralPath ($pluginLog + '.1'))) 'the source logs are left in place'

    # Missing inputs are errors, and no output is written.
    $absent = Join-Path $root 'absent.log'
    $noOutput = Join-Path $root 'should_not_exist.log'
    $code = Invoke-Merge -Arguments @('-PluginLog', $absent, '-AddonLog', $addonLog, '-Output', $noOutput) -WorkingDirectory $root
    Check (($code -ne 0) -and -not (Test-Path -LiteralPath $noOutput)) 'a missing plug-in log fails without writing output'
    $code = Invoke-Merge -Arguments @('-PluginLog', $pluginLog, '-AddonLog', $absent, '-Output', $noOutput) -WorkingDirectory $root
    Check (($code -ne 0) -and -not (Test-Path -LiteralPath $noOutput)) 'a missing addon log fails without writing output'

    # A log with no timestamped line is an error too.
    $empty = Join-Path $root 'empty_addon.log'
    [System.IO.File]::WriteAllText($empty, "no timestamps here`r`n", $utf8)
    $code = Invoke-Merge -Arguments @('-PluginLog', $pluginLog, '-AddonLog', $empty, '-Output', $noOutput) -WorkingDirectory $root
    Check (($code -ne 0) -and -not (Test-Path -LiteralPath $noOutput)) 'an addon log without timestamped lines fails without writing output'
}
finally {
    Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failures.Count -gt 0) {
    Write-Host ("{0} check(s) failed" -f $failures.Count)
    exit 1
}
Write-Host 'all merge script checks passed'
exit 0
