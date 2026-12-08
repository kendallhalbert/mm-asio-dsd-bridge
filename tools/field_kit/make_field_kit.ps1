<#
.SYNOPSIS
    Builds the field kit: the zip that is carried to the test computer.

.DESCRIPTION
    Packs the files listed in manifest.psd1 into
    out/field-kit/mm-asio-dsd-bridge-field-kit.zip, together with KIT.txt
    (git commit and a SHA-256 for every file).

    The script does not build anything. Build the release presets first:

        cmake --preset x86-release; cmake --build --preset x86-release
        cmake --preset x64-release; cmake --build --preset x64-release

    It stops with an error when a listed file is missing, when a binary has
    the wrong architecture, or when the finished zip does not contain exactly
    the listed entries.

    Works in Windows PowerShell 5.1 and PowerShell 7.

.PARAMETER RepoRoot
    Repository root. Default: two levels above this script.

.PARAMETER OutDir
    Where the zip is written. Default: <RepoRoot>\out\field-kit.

.PARAMETER Manifest
    Manifest file. Default: manifest.psd1 next to this script.

.PARAMETER X86BuildDir
    Directory that {x86-release} stands for. Default: <RepoRoot>\out\build\x86-release.

.PARAMETER X64BuildDir
    Directory that {x64-release} stands for. Default: <RepoRoot>\out\build\x64-release.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\field_kit\make_field_kit.ps1
#>
[CmdletBinding()]
param(
    [string]$RepoRoot = '',
    [string]$OutDir = '',
    [string]$Manifest = '',
    [string]$X86BuildDir = '',
    [string]$X64BuildDir = ''
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

if (-not $RepoRoot) {
    $RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
}
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
if (-not $OutDir) {
    $OutDir = Join-Path $RepoRoot 'out\field-kit'
}
$OutDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
if (-not $Manifest) {
    $Manifest = Join-Path $PSScriptRoot 'manifest.psd1'
}

if (-not $X86BuildDir) {
    $X86BuildDir = Join-Path $RepoRoot 'out\build\x86-release'
}
if (-not $X64BuildDir) {
    $X64BuildDir = Join-Path $RepoRoot 'out\build\x64-release'
}
$buildDirs = @{
    '{x86-release}' = $X86BuildDir
    '{x64-release}' = $X64BuildDir
}
$machineCodes = @{ 'x86' = 0x014C; 'x64' = 0x8664 }

function Resolve-Source {
    param([Parameter(Mandatory = $true)][string]$Source)
    $path = $Source
    foreach ($token in $buildDirs.Keys) {
        if ($path.StartsWith($token)) {
            return Join-Path $buildDirs[$token] $path.Substring($token.Length).TrimStart('/', '\')
        }
    }
    return Join-Path $RepoRoot $path
}

# Reads the COFF machine field of a PE file.
function Get-PeMachine {
    param([Parameter(Mandatory = $true)][string]$Path)
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 0x40 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) {
        throw "Not a PE file: $Path"
    }
    $peOffset = [System.BitConverter]::ToInt32($bytes, 0x3C)
    if ($peOffset -lt 0 -or ($peOffset + 6) -gt $bytes.Length -or
        $bytes[$peOffset] -ne 0x50 -or $bytes[$peOffset + 1] -ne 0x45 -or
        $bytes[$peOffset + 2] -ne 0 -or $bytes[$peOffset + 3] -ne 0) {
        throw "Not a PE file: $Path"
    }
    return [int][System.BitConverter]::ToUInt16($bytes, $peOffset + 4)
}

function Get-Sha256 {
    param([Parameter(Mandatory = $true)][byte[]]$Bytes)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return ([System.BitConverter]::ToString($sha.ComputeHash($Bytes))).Replace('-', '').ToLowerInvariant()
    }
    finally {
        $sha.Dispose()
    }
}

# Writes a zip from an ordered list of {Name; Bytes}. Entry names use forward
# slashes, which Compress-Archive in Windows PowerShell 5.1 does not guarantee.
function Write-Zip {
    param(
        [Parameter(Mandatory = $true)][System.IO.Stream]$Stream,
        [Parameter(Mandatory = $true)][object[]]$Entries
    )
    $archive = New-Object System.IO.Compression.ZipArchive($Stream, [System.IO.Compression.ZipArchiveMode]::Create, $true)
    try {
        foreach ($item in $Entries) {
            $entry = $archive.CreateEntry($item.Name, [System.IO.Compression.CompressionLevel]::Optimal)
            $target = $entry.Open()
            try {
                $target.Write($item.Bytes, 0, $item.Bytes.Length)
            }
            finally {
                $target.Dispose()
            }
        }
    }
    finally {
        $archive.Dispose()
    }
}

function Assert-ZipName {
    param([Parameter(Mandatory = $true)][string]$Name)
    if ($Name -match '\\' -or $Name.StartsWith('/') -or $Name -match '(^|/)\.\.(/|$)' -or $Name -match ':') {
        throw "Invalid destination '$Name' in the manifest: use a relative path with forward slashes."
    }
}

if (-not (Test-Path -LiteralPath $Manifest -PathType Leaf)) {
    throw "Manifest not found: $Manifest"
}
$kit = Import-PowerShellDataFile -LiteralPath $Manifest

$entries = New-Object System.Collections.Generic.List[object]
$missing = New-Object System.Collections.Generic.List[string]

# --- Addon packages -----------------------------------------------------------
foreach ($package in @($kit.Packages)) {
    Assert-ZipName -Name $package.Destination
    $sourceDir = Join-Path $RepoRoot $package.SourceDir
    $inner = New-Object System.Collections.Generic.List[object]
    foreach ($file in @($package.Files)) {
        Assert-ZipName -Name $file
        $path = Join-Path $sourceDir $file
        if (Test-Path -LiteralPath $path -PathType Leaf) {
            $inner.Add([pscustomobject]@{ Name = $file; Bytes = [System.IO.File]::ReadAllBytes($path) })
        }
        else {
            $missing.Add($path)
        }
    }
    if ($inner.Count -eq @($package.Files).Count) {
        # info.json must parse and carry the fields MediaMonkey requires.
        $infoItem = $inner | Where-Object { $_.Name -eq 'info.json' }
        if (-not $infoItem) {
            throw "$($package.Destination): an addon package needs info.json at its root."
        }
        $info = [System.Text.Encoding]::UTF8.GetString($infoItem.Bytes) | ConvertFrom-Json
        foreach ($field in 'title', 'id', 'description', 'version', 'type') {
            if (-not ($info.PSObject.Properties.Name -contains $field) -or -not $info.$field) {
                throw "$($package.Destination): info.json has no '$field'."
            }
        }
        $memory = New-Object System.IO.MemoryStream
        try {
            Write-Zip -Stream $memory -Entries $inner.ToArray()
            $entries.Add([pscustomobject]@{ Name = $package.Destination; Bytes = $memory.ToArray() })
        }
        finally {
            $memory.Dispose()
        }
    }
}

# --- Plain files --------------------------------------------------------------
foreach ($file in @($kit.Files)) {
    Assert-ZipName -Name $file.Destination
    $path = Resolve-Source -Source $file.Source
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        $missing.Add($path)
        continue
    }
    if ($file.ContainsKey('Machine')) {
        $expected = $machineCodes[$file.Machine]
        if ($null -eq $expected) {
            throw "Unknown Machine '$($file.Machine)' for $($file.Source) in the manifest."
        }
        $actual = Get-PeMachine -Path $path
        if ($actual -ne $expected) {
            throw ("{0} is not {1}: PE machine is 0x{2:X4}, expected 0x{3:X4}." -f $path, $file.Machine, $actual, $expected)
        }
    }
    $entries.Add([pscustomobject]@{ Name = $file.Destination; Bytes = [System.IO.File]::ReadAllBytes($path) })
}

if ($missing.Count -gt 0) {
    throw ("The field kit is incomplete. Missing file(s):`n  " + ($missing -join "`n  ") +
        "`nBuild the release presets first: cmake --build --preset x86-release; cmake --build --preset x64-release")
}

$names = @($entries | ForEach-Object { $_.Name })
$duplicates = @($names | Group-Object | Where-Object { $_.Count -gt 1 } | ForEach-Object { $_.Name })
if ($duplicates.Count -gt 0) {
    throw ("Duplicate destination(s) in the manifest: " + ($duplicates -join ', '))
}

# --- KIT.txt ------------------------------------------------------------------
$commit = 'unknown'
$dirty = ''
if (Get-Command git -ErrorAction SilentlyContinue) {
    # git reports line-ending notices on stderr; they must not stop the script.
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $head = (& git -C $RepoRoot rev-parse HEAD 2>$null)
        if ($LASTEXITCODE -eq 0 -and $head) {
            $commit = "$head".Trim()
            $status = (& git -C $RepoRoot status --porcelain 2>$null)
            if ($LASTEXITCODE -eq 0 -and $status) {
                $dirty = ' (with uncommitted changes)'
            }
        }
    }
    finally {
        $ErrorActionPreference = $previousPreference
    }
}

$kitText = New-Object System.Collections.Generic.List[string]
$kitText.Add('mm-asio-dsd-bridge field kit')
$kitText.Add(('built_utc : {0}' -f [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')))
$kitText.Add(('commit    : {0}{1}' -f $commit, $dirty))
$kitText.Add('')
$kitText.Add('Start with probe/README.md (the MediaMonkey behaviour probe).')
$kitText.Add('The ASIO host check is described in host/README.md.')
$kitText.Add('Qualification is qualify/QUALIFICATION_CHECKLIST.md. Run qualify/verify_bridge.ps1 before that checklist.')
$kitText.Add('')
$kitText.Add('SHA-256                                                           bytes  file')
foreach ($item in $entries) {
    $kitText.Add(('{0}  {1,9}  {2}' -f (Get-Sha256 -Bytes $item.Bytes), $item.Bytes.Length, $item.Name))
}
$kitBytes = [System.Text.Encoding]::UTF8.GetBytes(($kitText -join "`r`n") + "`r`n")
$entries.Insert(0, [pscustomobject]@{ Name = 'KIT.txt'; Bytes = $kitBytes })

# --- Write and verify ---------------------------------------------------------
if (-not (Test-Path -LiteralPath $OutDir)) {
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
}
$zipPath = Join-Path $OutDir $kit.ZipName
$tempPath = $zipPath + '.tmp'
$stream = [System.IO.File]::Open($tempPath, [System.IO.FileMode]::Create, [System.IO.FileAccess]::ReadWrite)
try {
    Write-Zip -Stream $stream -Entries $entries.ToArray()
}
finally {
    $stream.Dispose()
}

# Read the zip back: exactly the listed entries, each with the bytes that went in.
$expectedNames = @($entries | ForEach-Object { $_.Name })
$archive = [System.IO.Compression.ZipFile]::OpenRead($tempPath)
try {
    $actualNames = @($archive.Entries | ForEach-Object { $_.FullName })
    $difference = @(Compare-Object -ReferenceObject $expectedNames -DifferenceObject $actualNames)
    if ($difference.Count -gt 0) {
        throw ("Zip verification failed. Expected: " + ($expectedNames -join ', ') + ". Found: " + ($actualNames -join ', '))
    }
    foreach ($item in $entries) {
        $entry = $archive.GetEntry($item.Name)
        $buffer = New-Object System.IO.MemoryStream
        $source = $entry.Open()
        try {
            $source.CopyTo($buffer)
        }
        finally {
            $source.Dispose()
        }
        if ((Get-Sha256 -Bytes $buffer.ToArray()) -ne (Get-Sha256 -Bytes $item.Bytes)) {
            throw "Zip verification failed: $($item.Name) does not match its source."
        }
        if ($item.Name.EndsWith('.mmip')) {
            # The package itself must open and keep its files at the root.
            $buffer.Position = 0
            $inner = New-Object System.IO.Compression.ZipArchive($buffer, [System.IO.Compression.ZipArchiveMode]::Read)
            try {
                $innerNames = @($inner.Entries | ForEach-Object { $_.FullName })
                $nested = @($innerNames | Where-Object { $_ -match '[\\/]' -and $_ -notlike 'skin/icon/*' })
                if (-not ($innerNames -contains 'info.json') -or $nested.Count -gt 0) {
                    throw "Zip verification failed: $($item.Name) must hold info.json at the root. Only skin/icon entries may be nested."
                }
            }
            finally {
                $inner.Dispose()
            }
        }
        $buffer.Dispose()
    }
}
finally {
    $archive.Dispose()
}

Move-Item -LiteralPath $tempPath -Destination $zipPath -Force

Write-Host ("Field kit: {0}" -f $zipPath)
Write-Host ("Commit   : {0}{1}" -f $commit, $dirty)
foreach ($item in $entries) {
    Write-Host ("  {0,9}  {1}" -f $item.Bytes.Length, $item.Name)
}
