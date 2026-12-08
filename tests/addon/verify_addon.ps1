# Dev gate for the MediaMonkey addon: manifest, JavaScript syntax, the .mmip
# package, and a mock loopback that checks the HTTP bodies against the plugin.

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$addonDir = Join-Path $repoRoot 'addon\mmAsioDsdBridge'
$packageScript = Join-Path $repoRoot 'addon\package_mmip.ps1'
$clientTest = Join-Path $PSScriptRoot 'verify_client.js'
$failed = $false

function Check([bool]$condition, [string]$message) {
    if ($condition) {
        Write-Output "ok  $message"
    }
    else {
        Write-Output "FAIL  $message"
        $script:failed = $true
    }
}

$infoPath = Join-Path $addonDir 'info.json'
$info = Get-Content -LiteralPath $infoPath -Raw -Encoding utf8 | ConvertFrom-Json
Check ($info.title -eq 'ASIO DSD Bridge') 'title'
Check ($info.id -eq 'mmAsioDsdBridge') 'id'
Check ($info.version -eq '1.0.0') 'version'
Check ($info.type -eq 'general') 'type'
Check ([string]::IsNullOrWhiteSpace([string]$info.author) -eq $false) 'author'
Check ([string]::IsNullOrWhiteSpace([string]$info.description) -eq $false) 'description'
Check ($info.minAppVersion -eq '5.0.0') 'minAppVersion'
Check ($info.icon -eq 'icon.svg') 'icon field'

foreach ($iconPath in @(
        (Join-Path $addonDir 'icon.svg'),
        (Join-Path $addonDir 'skin\icon\asioDsdBridge.svg'))) {
    $icon = Get-Content -LiteralPath $iconPath -Raw -Encoding utf8
    Check ($icon.Contains('currentColor')) "icon uses currentColor ($([IO.Path]::GetFileName($iconPath)))"
    Check ($icon -notmatch '#[0-9A-Fa-f]{3,8}') "icon has no hardcoded color ($([IO.Path]::GetFileName($iconPath)))"
}

$node = Get-Command node -ErrorAction SilentlyContinue
Check ($null -ne $node) 'node is installed'
if ($null -ne $node) {
    foreach ($name in @('bridgeClient.js', 'init.js', 'actions_add.js')) {
        & node --check (Join-Path $addonDir $name)
        Check ($LASTEXITCODE -eq 0) "node --check $name"
    }
}

& $packageScript | Out-Null
$mmip = Join-Path $repoRoot 'out\mmAsioDsdBridge.mmip'
Check (Test-Path -LiteralPath $mmip) 'mmip exists'

Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead($mmip)
try {
    $names = @($archive.Entries | ForEach-Object { $_.FullName.Replace('\', '/') })
    Check ($names -contains 'info.json') 'info.json is at the archive root'
    foreach ($required in @('info.json', 'icon.svg', 'bridgeClient.js', 'init.js', 'actions_add.js', 'skin/icon/asioDsdBridge.svg')) {
        Check ($names -contains $required) "archive contains $required"
    }
    $unexpected = @($names | Where-Object { $_ -match '[\\/]' -and $_ -notlike 'skin/icon/*' })
    Check ($unexpected.Count -eq 0) 'the only nested archive entries are toolbar icons'
}
finally {
    $archive.Dispose()
}

if ($null -ne $node) {
    & node $clientTest
    Check ($LASTEXITCODE -eq 0) 'mock HTTP client matches the plugin contract'
}

if ($failed) {
    exit 1
}
exit 0
