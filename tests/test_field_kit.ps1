<#
.SYNOPSIS
    Tests tools/field_kit/make_field_kit.ps1: the kit it builds from the real
    manifest, and its refusal to build an incomplete or mismatched kit.
    Exits 0 when every check passes, 1 otherwise.

.PARAMETER X86BuildDir
    Directory holding the x86 binaries (out_mm_probe.dll, asio-bridge-host32.exe).

.PARAMETER X64BuildDir
    Directory holding the x64 binaries (asio-bridge-host64.exe). Default: <RepoRoot>\out\build\x64-release,
    which the x64-release preset must have built.
#>
[CmdletBinding()]
param(
    [string]$RepoRoot = '',
    [Parameter(Mandatory = $true)][string]$X86BuildDir,
    [string]$X64BuildDir = ''
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

if (-not $RepoRoot) {
    $RepoRoot = Split-Path -Parent $PSScriptRoot
}
if (-not $X64BuildDir) {
    $X64BuildDir = Join-Path $RepoRoot 'out\build\x64-release'
}
$script = Join-Path $RepoRoot 'tools\field_kit\make_field_kit.ps1'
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

# Runs the kit script in a child process and returns @{ Code; Output }.
function Invoke-Kit {
    param([string[]]$Arguments)
    $all = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-RepoRoot', $RepoRoot, '-X86BuildDir', $X86BuildDir, '-X64BuildDir', $X64BuildDir) + $Arguments
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $output = (& $shell @all 2>&1 | Out-String)
    $code = $LASTEXITCODE
    $ErrorActionPreference = $previous
    return @{ Code = $code; Output = $output }
}

function Get-Sha256 {
    param([byte[]]$Bytes)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return ([System.BitConverter]::ToString($sha.ComputeHash($Bytes))).Replace('-', '').ToLowerInvariant()
    }
    finally {
        $sha.Dispose()
    }
}

function Read-Entry {
    param($Archive, [string]$Name)
    $entry = $Archive.GetEntry($Name)
    if ($null -eq $entry) {
        return $null
    }
    $buffer = New-Object System.IO.MemoryStream
    $stream = $entry.Open()
    try {
        $stream.CopyTo($buffer)
    }
    finally {
        $stream.Dispose()
    }
    return , $buffer.ToArray()
}

$root = Join-Path ([System.IO.Path]::GetTempPath()) ("mmb-kit-test-" + $PID)
if (Test-Path -LiteralPath $root) {
    Remove-Item -LiteralPath $root -Recurse -Force
}
New-Item -ItemType Directory -Path $root | Out-Null

try {
    # --- The real manifest ----------------------------------------------------
    $outDir = Join-Path $root 'kit'
    $run = Invoke-Kit -Arguments @('-OutDir', $outDir)
    if ($run.Code -ne 0) {
        Write-Host $run.Output
    }
    Check ($run.Code -eq 0) 'the kit builds from the repository manifest'

    $zip = Join-Path $outDir 'mm-asio-dsd-bridge-field-kit.zip'
    Check (Test-Path -LiteralPath $zip) 'the zip has the documented name'
    Check (-not (Test-Path -LiteralPath ($zip + '.tmp'))) 'no temporary file is left behind'

    if (Test-Path -LiteralPath $zip) {
        $archive = [System.IO.Compression.ZipFile]::OpenRead($zip)
        try {
            $names = @($archive.Entries | ForEach-Object { $_.FullName } | Sort-Object)
            $expected = @(
                'KIT.txt',
                'addon/mmAsioDsdBridge.mmip',
                'host/README.md',
                'host/asio-bridge-host32.exe',
                'host/asio-bridge-host64.exe',
                'probe/README.md',
                'probe/merge_probe_logs.ps1',
                'probe/mmProbe.mmip',
                'probe/out_mm_probe.dll',
                'qualify/QUALIFICATION_CHECKLIST.md',
                'qualify/make_synthetic_dsf.ps1',
                'qualify/out_asio_bridge.dll',
                'qualify/verify_bridge.ps1',
                'qualify/winamp_host_harness.exe'
            ) | Sort-Object
            Check (($names -join '|') -ceq ($expected -join '|')) ("the zip holds exactly the listed files (found: " + ($names -join ', ') + ")")
            Check (@($names | Where-Object { $_.Contains('\') }).Count -eq 0) 'entry names use forward slashes'

            # Every file is byte-identical to its source.
            $sources = @{
                'probe/out_mm_probe.dll'     = Join-Path $X86BuildDir 'out_mm_probe.dll'
                'probe/merge_probe_logs.ps1' = Join-Path $RepoRoot 'tools\mm_probe\merge_probe_logs.ps1'
                'probe/README.md'            = Join-Path $RepoRoot 'tools\mm_probe\README.md'
                'host/asio-bridge-host64.exe' = Join-Path $X64BuildDir 'asio-bridge-host64.exe'
                'host/asio-bridge-host32.exe' = Join-Path $X86BuildDir 'asio-bridge-host32.exe'
                'host/README.md'             = Join-Path $RepoRoot 'tools\field_kit\host_README.md'
                'qualify/out_asio_bridge.dll' = Join-Path $X86BuildDir 'out_asio_bridge.dll'
                'qualify/winamp_host_harness.exe' = Join-Path $X86BuildDir 'winamp_host_harness.exe'
                'qualify/verify_bridge.ps1'  = Join-Path $RepoRoot 'tests\qualify\verify_bridge.ps1'
                'qualify/QUALIFICATION_CHECKLIST.md' = Join-Path $RepoRoot 'tests\qualify\QUALIFICATION_CHECKLIST.md'
                'qualify/make_synthetic_dsf.ps1' = Join-Path $RepoRoot 'tests\qualify\make_synthetic_dsf.ps1'
            }
            foreach ($name in $sources.Keys) {
                $packed = Read-Entry -Archive $archive -Name $name
                $same = ($null -ne $packed) -and ((Get-Sha256 -Bytes $packed) -eq (Get-Sha256 -Bytes ([System.IO.File]::ReadAllBytes($sources[$name]))))
                Check $same "$name matches its source"
            }

            # The addon package: a zip with the addon files at its root.
            $mmip = Read-Entry -Archive $archive -Name 'probe/mmProbe.mmip'
            Check ($null -ne $mmip) 'the addon package is present'
            if ($null -ne $mmip) {
                $inner = New-Object System.IO.Compression.ZipArchive((New-Object System.IO.MemoryStream(, $mmip)), [System.IO.Compression.ZipArchiveMode]::Read)
                try {
                    $innerNames = @($inner.Entries | ForEach-Object { $_.FullName } | Sort-Object)
                    Check (($innerNames -join '|') -ceq 'info.json|init.js') ("the .mmip holds info.json and init.js at its root (found: " + ($innerNames -join ', ') + ")")
                    foreach ($name in 'info.json', 'init.js') {
                        $packed = Read-Entry -Archive $inner -Name $name
                        $source = [System.IO.File]::ReadAllBytes((Join-Path $RepoRoot "tools\mm_probe\mmProbe\$name"))
                        Check (($null -ne $packed) -and ((Get-Sha256 -Bytes $packed) -eq (Get-Sha256 -Bytes $source))) "$name in the .mmip matches its source"
                    }
                    $info = [System.Text.Encoding]::UTF8.GetString((Read-Entry -Archive $inner -Name 'info.json')) | ConvertFrom-Json
                    Check ($info.id -eq 'mmProbe' -and $info.type -eq 'general' -and $info.version -match '^\d+\.\d+\.\d+$') 'info.json carries id, type and version'
                }
                finally {
                    $inner.Dispose()
                }
            }

            $bridge = Read-Entry -Archive $archive -Name 'addon/mmAsioDsdBridge.mmip'
            Check ($null -ne $bridge) 'the ASIO addon package is present'
            if ($null -ne $bridge) {
                $inner = New-Object System.IO.Compression.ZipArchive((New-Object System.IO.MemoryStream(, $bridge)), [System.IO.Compression.ZipArchiveMode]::Read)
                try {
                    $innerNames = @($inner.Entries | ForEach-Object { $_.FullName } | Sort-Object)
                    $bridgeExpected = @('actions_add.js', 'bridgeClient.js', 'icon.svg', 'info.json', 'init.js', 'skin/icon/asioDsdBridge.svg')
                    Check (($innerNames -join '|') -ceq ($bridgeExpected -join '|')) ("the bridge .mmip holds its files (found: " + ($innerNames -join ', ') + ")")
                    $info = [System.Text.Encoding]::UTF8.GetString((Read-Entry -Archive $inner -Name 'info.json')) | ConvertFrom-Json
                    Check ($info.id -eq 'mmAsioDsdBridge' -and $info.icon -eq 'icon.svg') 'the bridge info.json names the addon and its list icon'
                    $packedIcon = Read-Entry -Archive $inner -Name 'skin/icon/asioDsdBridge.svg'
                    $sourceIcon = [System.IO.File]::ReadAllBytes((Join-Path $RepoRoot 'addon\mmAsioDsdBridge\skin\icon\asioDsdBridge.svg'))
                    Check (($null -ne $packedIcon) -and ((Get-Sha256 -Bytes $packedIcon) -eq (Get-Sha256 -Bytes $sourceIcon))) 'the toolbar icon in the .mmip matches its source'
                }
                finally {
                    $inner.Dispose()
                }
            }

            # KIT.txt lists every other file with its SHA-256.
            $kitBytes = Read-Entry -Archive $archive -Name 'KIT.txt'
            Check ($null -ne $kitBytes) 'KIT.txt is present'
            if ($null -ne $kitBytes) {
                $kitText = [System.Text.Encoding]::UTF8.GetString($kitBytes)
                Check ($kitText -match '(?m)^commit\s+: (unknown|[0-9a-f]{40})') 'KIT.txt names the commit'
                foreach ($name in @($names | Where-Object { $_ -ne 'KIT.txt' })) {
                    $hash = Get-Sha256 -Bytes (Read-Entry -Archive $archive -Name $name)
                    $pattern = '(?m)^' + $hash + '\s+\d+\s+' + [regex]::Escape($name) + '\r?$'
                    Check ($kitText -match $pattern) "KIT.txt lists the SHA-256 of $name"
                }
            }
        }
        finally {
            $archive.Dispose()
        }
    }

    # --- A missing file fails the build and leaves no zip -----------------------
    $manifest = Join-Path $root 'missing.psd1'
    Set-Content -LiteralPath $manifest -Encoding ASCII -Value @"
@{
    ZipName  = 'kit.zip'
    Packages = @()
    Files    = @(
        @{ Source = 'tools/mm_probe/README.md'; Destination = 'probe/README.md' }
        @{ Source = 'tools/mm_probe/does_not_exist.bin'; Destination = 'probe/does_not_exist.bin' }
        @{ Source = '{x86-release}/also_missing.dll'; Destination = 'probe/also_missing.dll'; Machine = 'x86' }
    )
}
"@
    $outDir = Join-Path $root 'missing'
    $run = Invoke-Kit -Arguments @('-OutDir', $outDir, '-Manifest', $manifest)
    Check ($run.Code -ne 0) 'a missing file is an error'
    Check ($run.Output -match 'does_not_exist\.bin' -and $run.Output -match 'also_missing\.dll') 'the error names every missing file'
    Check (-not (Test-Path -LiteralPath (Join-Path $outDir 'kit.zip'))) 'no zip is written when a file is missing'

    # --- A missing addon file fails too ----------------------------------------
    $manifest = Join-Path $root 'missing_addon.psd1'
    Set-Content -LiteralPath $manifest -Encoding ASCII -Value @"
@{
    ZipName  = 'kit.zip'
    Packages = @(
        @{ Destination = 'probe/mmProbe.mmip'; SourceDir = 'tools/mm_probe/mmProbe'; Files = @('info.json', 'init.js', 'absent.js') }
    )
    Files    = @()
}
"@
    $outDir = Join-Path $root 'missing_addon'
    $run = Invoke-Kit -Arguments @('-OutDir', $outDir, '-Manifest', $manifest)
    Check (($run.Code -ne 0) -and ($run.Output -match 'absent\.js')) 'a missing addon file is an error that names the file'
    Check (-not (Test-Path -LiteralPath (Join-Path $outDir 'kit.zip'))) 'no zip is written when an addon file is missing'

    # --- A binary of the wrong architecture is refused -------------------------
    $manifest = Join-Path $root 'wrong_arch.psd1'
    Set-Content -LiteralPath $manifest -Encoding ASCII -Value @"
@{
    ZipName  = 'kit.zip'
    Packages = @()
    Files    = @(
        @{ Source = '{x86-release}/out_mm_probe.dll'; Destination = 'probe/out_mm_probe.dll'; Machine = 'x64' }
    )
}
"@
    $outDir = Join-Path $root 'wrong_arch'
    $run = Invoke-Kit -Arguments @('-OutDir', $outDir, '-Manifest', $manifest)
    Check (($run.Code -ne 0) -and ($run.Output -match 'is not x64')) 'a binary of the wrong architecture is an error'
    Check (-not (Test-Path -LiteralPath (Join-Path $outDir 'kit.zip'))) 'no zip is written for a wrong-architecture binary'

    # --- A destination that escapes the zip root is refused --------------------
    $manifest = Join-Path $root 'bad_destination.psd1'
    Set-Content -LiteralPath $manifest -Encoding ASCII -Value @"
@{
    ZipName  = 'kit.zip'
    Packages = @()
    Files    = @(
        @{ Source = 'tools/mm_probe/README.md'; Destination = '../README.md' }
    )
}
"@
    $outDir = Join-Path $root 'bad_destination'
    $run = Invoke-Kit -Arguments @('-OutDir', $outDir, '-Manifest', $manifest)
    Check (($run.Code -ne 0) -and -not (Test-Path -LiteralPath (Join-Path $outDir 'kit.zip'))) 'a destination outside the zip root is an error'
}
finally {
    Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failures.Count -gt 0) {
    Write-Host ("{0} check(s) failed" -f $failures.Count)
    exit 1
}
Write-Host 'all field kit checks passed'
exit 0
