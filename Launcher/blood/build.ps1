#requires -Version 7
param([switch]$Release, [switch]$Test, [string]$Out = 'build/HSEnhancerLauncher.exe', [string]$Blood)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $version = (Select-String launcher/package.blood -Pattern 'version: "(.+)"').Matches[0].Groups[1].Value
    $quad = (Select-String hse/app/state.blood -Pattern 'VERSION: Version = Version \{ major: (\d+), minor: (\d+), patch: (\d+) \}').Matches[0].Groups[1..3].Value -join '.'
    # A launcher that takes itself for an older one would update for ever.
    if ($quad -ne $version) { throw "VERSION in hse/app/state.blood is $quad, but launcher/package.blood says $version." }

    if (-not (Get-Command cl.exe -ErrorAction Ignore)) {
        $studio = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $studio) { throw 'Visual C++ is missing.' }
        Import-Module "$studio\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
        Enter-VsDevShell -VsInstallPath $studio -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
        $env:PATH = "$studio\VC\Tools\Llvm\x64\bin;$env:PATH"
    }
    # The compiler's own repository is a neighbour of this one, or of a folder that holds it.
    for ($near = $PSScriptRoot; -not $Blood -and $near; $near = Split-Path $near) { if (Test-Path "$near\blood\target\win\blood.exe") { $Blood = "$near\blood\target\win" } }
    if (-not $Blood -or -not (Test-Path "$Blood\blood.exe")) { throw 'There is no blood.exe; say which folder has it with -Blood.' }
    $env:BLOOD_STD_STORE = "$Blood\std-store"
    if ($Test) {
        & $Blood\blood.exe test
        if ($LASTEXITCODE) { throw 'blood test failed.' }
        return
    }
    $kit = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\x64\rc.exe" | Sort-Object { [version]$_.Directory.Parent.Name } | Select-Object -Last 1
    if (-not $kit) { throw 'The Windows SDK is missing: rc.exe was not found.' }
    $sdk = $kit.FullName -replace '\\bin\\(10[^\\]+)\\.*', '\Include\$1\um'
    # rc.exe can give the version to all but the manifest, which it takes as it is.
    New-Item -ItemType Directory -Force build | Out-Null
    (Get-Content -Raw launcher/win/launcher.manifest).Replace('0.0.0.0', "$version.0") | Set-Content -NoNewline build/launcher.manifest
    & $kit.FullName /nologo "/dVERSION_QUAD=$($version.Replace('.', ',')),0" "/dVERSION_TEXT=`"$version.0`"" "/i$sdk" "/i$($sdk -replace 'um$', 'shared')" /fo launcher/win/launcher.res launcher/win/launcher.rc
    if ($LASTEXITCODE) { throw 'rc.exe failed.' }

    New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
    $flags = @()
    if ($Release) {
        # Needs SSE4.2: PCs from about 2011 on have it.
        $env:BLOOD_CPU = 'x86-64-v2'
        $flags += '--release', '--opt', 's', '--lto', 'full'
    }
    & $Blood\blood.exe build launcher.main -o $Out @flags
    if ($LASTEXITCODE) { throw 'blood build failed.' }
    if ($Release) {
        # Blood has the linker put a hash where the date goes, which reads as a year like 2090 and looks forged to an antivirus.
        $image = [IO.File]::ReadAllBytes((Resolve-Path $Out))
        [BitConverter]::GetBytes([uint32](git log -1 --format=%ct)).CopyTo($image, [BitConverter]::ToInt32($image, 0x3c) + 8)
        [IO.File]::WriteAllBytes((Resolve-Path $Out), $image)
        editbin.exe /nologo /release $Out
        if ($LASTEXITCODE) { throw 'editbin failed.' }
    }
} finally { Pop-Location }
