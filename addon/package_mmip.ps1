# Packs the MediaMonkey addon into out/mmAsioDsdBridge.mmip.
# info.json sits at the archive root, which is what Tools > Addons > Add requires.
# Nested files keep their path, so skin/icon/asioDsdBridge.svg is the toolbar icon.

$ErrorActionPreference = 'Stop'

$addonDir = Join-Path $PSScriptRoot 'mmAsioDsdBridge'
$repoRoot = Split-Path -Parent $PSScriptRoot
$outDir = Join-Path $repoRoot 'out'
$destination = Join-Path $outDir 'mmAsioDsdBridge.mmip'

if (-not (Test-Path -LiteralPath $addonDir)) {
    throw "Addon directory not found: $addonDir"
}

$files = @(Get-ChildItem -LiteralPath $addonDir -Recurse -File | Sort-Object FullName)
if ($files.Count -eq 0) {
    throw "Addon directory is empty: $addonDir"
}

New-Item -ItemType Directory -Force -Path $outDir | Out-Null
if (Test-Path -LiteralPath $destination) {
    Remove-Item -LiteralPath $destination -Force
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$archive = [System.IO.Compression.ZipFile]::Open($destination, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    $prefixLength = $addonDir.TrimEnd('\').Length + 1
    foreach ($file in $files) {
        $entryName = $file.FullName.Substring($prefixLength).Replace('\', '/')
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $archive, $file.FullName, $entryName, [System.IO.Compression.CompressionLevel]::Optimal)
    }
}
finally {
    $archive.Dispose()
}

Write-Output $destination
