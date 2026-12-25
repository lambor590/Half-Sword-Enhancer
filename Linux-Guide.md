# Half Sword Enhancer on Linux and Steam Deck

**Credits:** Thanks to digitalyeti for the original Linux guide.

This guide is for the final version of **Half Sword**, not the demo.

## With the launcher

1. Download [HSEnhancerLauncher.exe](https://github.com/lambor590/Half-Sword-Enhancer/releases/latest/download/HSEnhancerLauncher.exe).
2. In Steam, right-click **Half Sword**, then select **Manage → Browse local files**.
3. Copy `HSEnhancerLauncher.exe` into that folder, next to `HalfSwordUE5.exe`.
4. In Steam, right-click **Half Sword**, open **Properties → General**, and enter this in **Launch Options**:

   ```text
   bash -c 'exec "${@/HalfSwordUE5.exe/HSEnhancerLauncher.exe}"' -- %command%
   ```

5. Press **Play** in Steam. The launcher opens instead of the game: install HSE there and press its **Play**.

Steam shows Half Sword as running for as long as the launcher is open. ShareCode links don't open the launcher on Linux: copy the code and import it in **Armory**.

### If something fails

The launcher keeps its files in `steamapps/compatdata/2397300/pfx/drive_c/users/steamuser/AppData/Local/Half Sword Enhancer`, in the Steam library that has the game.

- In **Doctor**, press **Save report** and send us the ZIP on Discord. It is in `diagnostics`, and leaves out your user name.
- If the launcher doesn't open, send `logs/launcher.log`.
- If that file isn't there, put `PROTON_LOG=1` before `bash` in the launch options, press **Play** again, and send `steam-2397300.log` from your home folder. This one may contain your user name.

## Without the launcher

1. Download [HSEnhancer-Mod.zip](https://github.com/lambor590/Half-Sword-Enhancer/releases/latest/download/HSEnhancer-Mod.zip).
2. Open the ZIP and locate these files:
   - `winmm.dll`
   - `HSEnhancer.dll`
3. In Steam, right-click **Half Sword**, then select **Manage → Browse local files**.
4. Open `HalfSwordUE5/Binaries/Win64`.
5. Copy `winmm.dll` and `HSEnhancer.dll` into that folder, next to `HalfSwordUE5-Win64-Shipping.exe`.
6. In Steam, right-click **Half Sword**, open **Properties → General**, and enter this in **Launch Options**:

   ```text
   WINEDLLOVERRIDES="winmm=n,b" %command%
   ```

Launch Half Sword normally through Steam. The interface is visible by default; press **Insert** to hide or show it.
