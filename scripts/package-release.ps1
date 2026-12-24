param(
    [Parameter(Mandatory)]
    [ValidateSet("release", "experimental")]
    [string]$Channel,

    [Parameter(Mandatory)]
    [ValidatePattern("^\d+\.\d+\.\d+$")]
    [string]$Version,

    [Parameter(Mandatory)]
    [ValidatePattern("^[A-Za-z0-9._-]{1,64}$")]
    [string]$BuildId,

    [Parameter(Mandatory)]
    [uint64]$Sequence
)

$ErrorActionPreference = "Stop"
if ($Sequence -eq 0) {
    throw "Package sequence must be greater than zero"
}

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$outputDirectory = Join-Path $repositoryRoot "release_files"
$bundleDirectory = Join-Path $outputDirectory "bundle"
$archivePath = Join-Path $outputDirectory "HSEnhancer-Mod.zip"
$modFiles = @("HSEnhancer.dll", "winmm.dll", "main.dll")
$documentFiles = @("README.txt", "Linux-Guide.md")

$modSources = @($modFiles | ForEach-Object { Join-Path $repositoryRoot "bin/$_" })
$documentSources = @($documentFiles | ForEach-Object { Join-Path $repositoryRoot $_ })
foreach ($sourceFile in $modSources + $documentSources) {
    if (-not (Test-Path -LiteralPath $sourceFile -PathType Leaf)) {
        throw "Required package file not found: $sourceFile"
    }
}

foreach ($stalePath in $bundleDirectory, $archivePath) {
    if (Test-Path -LiteralPath $stalePath) {
        Remove-Item -LiteralPath $stalePath -Recurse -Force
    }
}

New-Item -ItemType Directory -Force -Path $bundleDirectory | Out-Null
Copy-Item -LiteralPath $modSources -Destination $bundleDirectory
Copy-Item -LiteralPath $documentSources -Destination $bundleDirectory

function Get-Sha256([string]$Path) {
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
}

$manifest = @(
    "[Package]"
    "format=2"
    "channel=$Channel"
    "version=$Version"
    "build=$BuildId"
    "sequence=$Sequence"
    ""
    "[Files]"
    $modFiles | ForEach-Object { "$_=$(Get-Sha256 (Join-Path $bundleDirectory $_))" }
)
$manifest | Set-Content -LiteralPath (Join-Path $bundleDirectory "package.ini") -Encoding utf8NoBOM

Compress-Archive -Path (Join-Path $bundleDirectory "*") -DestinationPath $archivePath -CompressionLevel Optimal
Remove-Item -LiteralPath $bundleDirectory -Recurse -Force

Write-Host "Created $archivePath"
