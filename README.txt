Half Sword Enhancer installation

This package contains the mod files for the full game (not the Demo).

Recommended: HSE Launcher (Windows)

Download and run HSEnhancerLauncher.exe from GitHub Releases or halfswordenhancer.com.
It needs no installation: keep it wherever you like. It installs and updates
Half Sword Enhancer across channels, and manages presets, textures, and saves.

Manual installation (Windows)

1. Close Half Sword.
2. Right-click Half Sword in Steam -> Manage -> Browse local files.
   Open HalfSwordUE5\Binaries\Win64.
3. Copy "winmm.dll" and "HSEnhancer.dll" from this archive into Win64,
   next to HalfSwordUE5-Win64-Shipping.exe.

If you use UE4SS, replace step 3:
- Copy "HSEnhancer.dll" into Win64 and "main.dll" into
  Win64\ue4ss\Mods\HSEnhancer\dlls. Create the folders if needed.
- Make sure Win64\ue4ss\Mods\mods.txt contains "HSEnhancer : 1".
- Do not copy HSE's "winmm.dll". Remove it if previously installed without UE4SS.

How to uninstall

1. Close Half Sword and open its Win64 folder.
2. Delete "HSEnhancer.dll" and:
   - Without UE4SS: delete HSE's "winmm.dll".
   - With UE4SS: delete "ue4ss\Mods\HSEnhancer" and remove "HSEnhancer : 1" from mods.txt.

Settings and presets live in %LOCALAPPDATA%\Half Sword Enhancer\.

Half Sword Demo

Download legacy v0.5.2 and follow its manual installation steps:
https://github.com/lambor590/Half-Sword-Enhancer/releases/download/v0.5.2/HSEnhancer.zip

Linux and Steam Deck

For the full game through Proton, follow the included Linux-Guide.md.
