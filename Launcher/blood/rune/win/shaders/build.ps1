# Compiles the shaders to the bytecode gfx_win.c embeds. Run after editing an .hlsl file.
param([string]$Fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    foreach ($job in 'uber vs vs_5_0', 'uber fs ps_5_0', 'torch vs_main vs_5_0', 'torch fs_main ps_5_0', 'torch fs_ignite ps_5_0', 'torch vs_mote vs_5_0', 'torch fs_mote ps_5_0',
        'flame carry cs_5_0', 'flame twist cs_5_0', 'flame spread cs_5_0', 'flame press_even cs_5_0', 'flame press_odd cs_5_0', 'flame ease cs_5_0', 'flame glow cs_5_0', 'flame drift cs_5_0') {
        $file, $entry, $target = $job -split ' '
        # /Ges and /O3 are the flags wgpu compiles the Rust launcher's shaders with.
        & $Fxc /nologo /O3 /Ges /T $target /E $entry /Fo "${file}_$entry.cso" /Qstrip_debug /Qstrip_reflect "$file.hlsl"
        if ($LASTEXITCODE) { throw "fxc failed on $job" }
    }
} finally { Pop-Location }
