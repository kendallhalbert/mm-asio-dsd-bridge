<#
.SYNOPSIS
    Merges the two MediaMonkey probe logs into one file ordered by time.

.DESCRIPTION
    out_mm_probe.dll writes probe_out.log (every output-plugin call).
    The mmProbe addon writes probe_addon.log (every player event).
    Both start each line with a UTC timestamp, 2026-12-05T18:04:11.482Z.
    This script interleaves them into probe_merged.log:

        2026-12-05T18:04:11.482Z ADDON  state=trackChanged current="..." next="..."
        2026-12-05T18:04:11.497Z OUT    [INFO] [4120:5332] [probe] Close was_open=1 ...

    Two lines with the same millisecond keep an arbitrary but stable order
    (ADDON before OUT); treat them as simultaneous.

    Works in Windows PowerShell 5.1 and PowerShell 7. Reads only; the two
    source logs are left untouched.

.PARAMETER PluginLog
    probe_out.log. Default: %LOCALAPPDATA%\mm-asio-dsd-bridge\logs\probe_out.log.
    Rotated archives next to it (.1 to .3) are included.

.PARAMETER AddonLog
    probe_addon.log. Default: searched for in the MediaMonkey data folders
    under %APPDATA%. The addon shows the exact path in a toast when MediaMonkey
    starts; pass it here if the search finds nothing.

.PARAMETER Output
    The merged file. Default: probe_merged.log in the current directory.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\merge_probe_logs.ps1

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\merge_probe_logs.ps1 -AddonLog "D:\MM\Portable\probe_addon.log"
#>
[CmdletBinding()]
param(
    [string]$PluginLog = (Join-Path $env:LOCALAPPDATA 'mm-asio-dsd-bridge\logs\probe_out.log'),
    [string]$AddonLog = '',
    [string]$Output = (Join-Path (Get-Location) 'probe_merged.log')
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$timestampPattern = '^(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z) ?(.*)$'

function Find-AddonLog {
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($env:APPDATA -and (Test-Path -LiteralPath $env:APPDATA)) {
        Get-ChildItem -LiteralPath $env:APPDATA -Directory -Filter 'MediaMonkey*' -ErrorAction SilentlyContinue |
            ForEach-Object { $candidates.Add((Join-Path $_.FullName 'probe_addon.log')) }
    }
    $found = @($candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf })
    if ($found.Count -gt 1) {
        # Several MediaMonkey profiles: take the log written most recently.
        $found = @($found | Sort-Object { (Get-Item -LiteralPath $_).LastWriteTimeUtc } -Descending)
        Write-Warning ("Several addon logs found; using the newest: {0}" -f $found[0])
    }
    if ($found.Count -ge 1) {
        return $found[0]
    }
    return ''
}

# Returns the log entries of one file. A line without a leading timestamp
# belongs to the entry above it.
function Read-LogEntries {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Source,
        [Parameter(Mandatory = $true)][int]$Rank
    )
    $entries = New-Object System.Collections.Generic.List[object]
    # ReadAllLines honours a byte order mark (UTF-8 or UTF-16) and assumes UTF-8 without one.
    $lines = [System.IO.File]::ReadAllLines($Path)
    $sequence = 0
    $skipped = 0
    foreach ($raw in $lines) {
        $line = $raw.Trim([char]0xFEFF, [char]0).TrimEnd()
        if ($line.Length -eq 0) {
            continue
        }
        $match = [regex]::Match($line, $timestampPattern)
        if ($match.Success) {
            $text = $match.Groups[2].Value
            if ($Source -eq 'ADDON' -and $text.StartsWith('[addon] ')) {
                $text = $text.Substring(8)
            }
            $entries.Add([pscustomobject]@{
                    Timestamp = $match.Groups[1].Value
                    Rank      = $Rank
                    Sequence  = $sequence
                    Source    = $Source
                    Text      = $text
                })
            $sequence++
        }
        elseif ($entries.Count -gt 0) {
            $last = $entries[$entries.Count - 1]
            $last.Text = $last.Text + ' | ' + $line
        }
        else {
            $skipped++
        }
    }
    if ($skipped -gt 0) {
        Write-Warning ("{0}: ignored {1} leading line(s) without a timestamp." -f $Path, $skipped)
    }
    return , $entries
}

if (-not $AddonLog) {
    $AddonLog = Find-AddonLog
}

$problems = @()
if (-not (Test-Path -LiteralPath $PluginLog -PathType Leaf)) {
    $problems += "Output-plugin log not found: $PluginLog`n  Was 'MM Probe (silent, logs calls)' selected as the output plug-in, and was something played?"
}
if (-not $AddonLog) {
    $problems += "Addon log probe_addon.log not found under $env:APPDATA\MediaMonkey*.`n  Start MediaMonkey, read the path in the 'MM Probe is logging player events to ...' toast, and pass it with -AddonLog."
}
elseif (-not (Test-Path -LiteralPath $AddonLog -PathType Leaf)) {
    $problems += "Addon log not found: $AddonLog"
}
if ($problems.Count -gt 0) {
    throw ($problems -join "`n")
}

$PluginLog = (Resolve-Path -LiteralPath $PluginLog).Path
$AddonLog = (Resolve-Path -LiteralPath $AddonLog).Path

# Oldest archive first, live file last, so Sequence follows write order.
$pluginFiles = @()
foreach ($suffix in '.3', '.2', '.1', '') {
    $candidate = $PluginLog + $suffix
    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
        $pluginFiles += $candidate
    }
}

$all = New-Object System.Collections.Generic.List[object]
$pluginCount = 0
$fileIndex = 0
foreach ($file in $pluginFiles) {
    $entries = Read-LogEntries -Path $file -Source 'OUT' -Rank 1
    foreach ($entry in $entries) {
        # Keep write order across the rotated files.
        $entry.Sequence = ($fileIndex * 10000000) + $entry.Sequence
        $all.Add($entry)
    }
    $pluginCount += $entries.Count
    $fileIndex++
}
$addonEntries = Read-LogEntries -Path $AddonLog -Source 'ADDON' -Rank 0
foreach ($entry in $addonEntries) {
    $all.Add($entry)
}

if ($pluginCount -eq 0) {
    throw "No timestamped lines in $PluginLog."
}
if ($addonEntries.Count -eq 0) {
    throw "No timestamped lines in $AddonLog."
}

# Timestamps are fixed-width UTC, so ordinal string order is time order.
$sorted = $all | Sort-Object -Property Timestamp, Rank, Sequence

$result = New-Object System.Collections.Generic.List[string]
$result.Add('# mm-asio-dsd-bridge MediaMonkey probe, merged log')
$result.Add(('# merged_utc : {0}' -f [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ss.fffZ')))
$result.Add(('# OUT        : {0} line(s) from {1}' -f $pluginCount, ($pluginFiles -join ', ')))
$result.Add(('# ADDON      : {0} line(s) from {1}' -f $addonEntries.Count, $AddonLog))
$result.Add('# Lines with the same millisecond are simultaneous; their order is not significant.')
foreach ($entry in $sorted) {
    $result.Add(('{0} {1} {2}' -f $entry.Timestamp, $entry.Source.PadRight(6), $entry.Text))
}

# .NET resolves relative paths against the process directory, not the PowerShell location.
$Output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$outputDirectory = Split-Path -Parent $Output
if ($outputDirectory -and -not (Test-Path -LiteralPath $outputDirectory)) {
    New-Item -ItemType Directory -Path $outputDirectory -Force | Out-Null
}
[System.IO.File]::WriteAllLines($Output, $result, (New-Object System.Text.UTF8Encoding($false)))

Write-Host ("Merged {0} output-plugin line(s) and {1} addon line(s)." -f $pluginCount, $addonEntries.Count)
Write-Host ("Wrote {0}" -f (Resolve-Path -LiteralPath $Output).Path)
Write-Host 'This file contains the full paths of the tracks you played. Review it before sending.'
