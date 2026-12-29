#requires -Version 7
# Keeps the experimental-latest release, the only place where the C++ launchers and the mod look for experimental builds.
# Those launchers want a package of their own format with a launcher in it, and that is how they get this one.
param(
    [Parameter(Mandatory)][string]$ModPackage,
    # By default, the one of the newest launcher release.
    [string]$Launcher,
    [switch]$Publish
)
$ErrorActionPreference = 'Stop'
$repository = 'lambor590/Half-Sword-Enhancer'
$out = Join-Path (Split-Path $PSScriptRoot) 'release_files/latest'
if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
$files = New-Item -ItemType Directory -Force (Join-Path $out 'bundle/Manual Install')

if (-not $Launcher) {
    $tag = (gh release list --repo $repository --exclude-drafts --limit 100 --json tagName | ConvertFrom-Json).tagName -like 'launcher-v*' | Sort-Object { [version]$_.Substring(10) } | Select-Object -Last 1
    if (-not $tag) { throw 'Release the launcher first.' }
    gh release download $tag --repo $repository --pattern HSEnhancerLauncher.exe --dir $out
    if ($LASTEXITCODE) { throw "The launcher of $tag was not downloaded." }
    $Launcher = Join-Path $out 'HSEnhancerLauncher.exe'
}

Expand-Archive -LiteralPath $ModPackage -DestinationPath (Join-Path $out 'mod')
foreach ($name in 'HSEnhancer.dll', 'winmm.dll', 'main.dll') { Copy-Item -LiteralPath (Join-Path $out "mod/$name") -Destination $files }
$exe = Copy-Item -LiteralPath $Launcher -Destination (Join-Path $out 'bundle/HSEnhancerLauncher.exe') -PassThru

$manifest = Get-Content -LiteralPath (Join-Path $out 'mod/package.ini')
$build = ($manifest -match '^build=')[0] -replace '^build='
if ($build -notmatch '^[0-9a-f]{40}$') { throw 'The mod package does not name its commit.' }
# They want an experimental package, even when it holds a stable build, with the version of the launcher in it.
$version = $exe.VersionInfo.FileVersionRaw.ToString(3)
$manifest = $manifest -replace '^format=.*', 'format=1' -replace '^channel=.*', 'channel=experimental' -replace '^version=.*', "version=$version"
$manifest += "HSEnhancerLauncher.exe=$((Get-FileHash -LiteralPath $exe).Hash.ToLowerInvariant())"
$manifest | Set-Content -LiteralPath (Join-Path $files 'package.ini') -Encoding utf8NoBOM

$zip = Join-Path $out 'HSEnhancer.zip'
Compress-Archive -Path (Join-Path $out 'bundle/*') -DestinationPath $zip
$notes = Join-Path $out 'notes.md'
@(
    'The newest build, with the launcher and the files to install it by hand.'
    ''
    "<!-- hse-package:$build -->"
    "<!-- hse-launcher:$((Get-FileHash -Algorithm SHA1 -LiteralPath $exe).Hash.ToLowerInvariant()) -->"
) | Set-Content -LiteralPath $notes -Encoding utf8NoBOM
Write-Host "Ready in $out."
if (-not $Publish) { return }

gh release upload experimental-latest $zip --repo $repository --clobber
if ($LASTEXITCODE) { throw 'The package was not uploaded.' }
gh release edit experimental-latest --repo $repository --notes-file $notes
if ($LASTEXITCODE) { throw 'The notes were not changed.' }
