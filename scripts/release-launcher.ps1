#requires -Version 7
# Tests and builds the launcher, and with -Publish releases it. GitHub can't build it: the Blood compiler it needs is only on this PC.
param([switch]$Publish)
$ErrorActionPreference = 'Stop'
$repository = 'lambor590/Half-Sword-Enhancer'
$root = Split-Path $PSScriptRoot
$out = Join-Path $root 'release_files'
$exe = Join-Path $out 'HSEnhancerLauncher.exe'

$version = (Select-String (Join-Path $root 'Launcher/blood/launcher/package.blood') -Pattern 'version: "(.+)"').Matches[0].Groups[1].Value
$tag = "launcher-v$version"
if ($Publish) {
    if (git -C $root status --porcelain --untracked-files=no) { throw 'There are uncommitted changes.' }
    if ((gh release list --repo $repository --limit 1000 --json tagName | ConvertFrom-Json).tagName -contains $tag) { throw "$tag is already released." }
    if ($LASTEXITCODE) { throw 'GitHub did not list the releases.' }
}

& (Join-Path $root 'Launcher/blood/build.ps1') -Test
& (Join-Path $root 'Launcher/blood/build.ps1') -Release -Out $exe
$sum = (Get-FileHash -Algorithm SHA256 -LiteralPath $exe).Hash.ToLowerInvariant()
"$sum  HSEnhancerLauncher.exe" | Set-Content -LiteralPath "$exe.sha256" -Encoding utf8NoBOM
Write-Host "$tag is ready in $out."
if (-not $Publish) { return }

# Launchers up to v0.5.3 take the latest release for the mod's.
gh release create $tag $exe "$exe.sha256" --repo $repository --title "HSE Launcher v$version" --latest=false --notes "<!-- hse-launcher-sha256:$sum -->"
if ($LASTEXITCODE) { throw "$tag was not released." }
