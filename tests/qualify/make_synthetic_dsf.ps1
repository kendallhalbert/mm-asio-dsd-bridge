# Writes a stereo DSD64 DSF of silence (pad byte 0x69, LSB-first).
# The header is the 92-byte layout src/host/dsf_reader.cpp accepts.
# Duration is a whole number of 4096-byte blocks, just under -Seconds.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Destination,
    [int]$Seconds = 8
)

$ErrorActionPreference = 'Stop'

if ($Seconds -lt 1 -or $Seconds -gt 60) {
    throw '-Seconds must be from 1 to 60.'
}

$rate = [uint32]2822400
$block = [uint32]4096
$channels = [uint32]2
$groups = [uint64][Math]::Floor(($rate * $Seconds) / $block)
if ($groups -lt 1) {
    throw 'The requested duration is shorter than one DSF block.'
}
$bytesPerChannel = $groups * $block
$sampleCount = $bytesPerChannel * 8
$audioBytes = $bytesPerChannel * $channels
$fileSize = [uint64]92 + $audioBytes

$directory = Split-Path -Parent $Destination
if ($directory -and -not (Test-Path -LiteralPath $directory)) {
    New-Item -ItemType Directory -Path $directory | Out-Null
}

$stream = [System.IO.File]::Open($Destination, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
$writer = New-Object System.IO.BinaryWriter($stream)
try {
    $writer.Write([System.Text.Encoding]::ASCII.GetBytes('DSD '))
    $writer.Write([uint64]28)
    $writer.Write([uint64]$fileSize)
    $writer.Write([uint64]0)
    $writer.Write([System.Text.Encoding]::ASCII.GetBytes('fmt '))
    $writer.Write([uint64]52)
    $writer.Write([uint32]1)          # version
    $writer.Write([uint32]0)          # DSD raw
    $writer.Write([uint32]2)          # stereo channel type
    $writer.Write([uint32]$channels)
    $writer.Write([uint32]$rate)
    $writer.Write([uint32]1)          # LSB-first
    $writer.Write([uint64]$sampleCount)
    $writer.Write([uint32]$block)
    $writer.Write([uint32]0)
    $writer.Write([System.Text.Encoding]::ASCII.GetBytes('data'))
    $writer.Write([uint64](12 + $audioBytes))

    $chunk = New-Object byte[] 65536
    for ($index = 0; $index -lt $chunk.Length; $index++) {
        $chunk[$index] = 0x69
    }
    $remaining = [int64]$audioBytes
    while ($remaining -gt 0) {
        $count = [int][Math]::Min($remaining, $chunk.Length)
        $writer.Write($chunk, 0, $count)
        $remaining -= $count
    }
}
finally {
    $writer.Dispose()
    $stream.Dispose()
}

Write-Output $Destination
