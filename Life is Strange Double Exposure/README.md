# LIFE-IS-STRANGE-DOUBLE-EXPOSURE-Any-Aspect-Ratio

[![GitHub](https://img.shields.io/badge/GitHub-TLin--Y-181717?style=for-the-badge&logo=github&logoColor=white)](https://github.com/TLin-Y/SteamAnyAspectRatioMods) [![Support on Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20me-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/lin66961)

![Life is Strange: Double Exposure at 4:3, 16:10 and 48:9](https://raw.githubusercontent.com/TLin-Y/SteamAnyAspectRatioMods/main/Life%20is%20Strange%20Double%20Exposure/demo.jpg)

The game fills the whole screen with no black bars, from 4:3 up to ultrawide and triple-monitor setups. Exploration, dialogue and cutscenes all show the full picture. Menus and subtitles stay in a centred 16:9 block, the inventory and notices sit further out on wide screens, and Max's photos keep the framing of the original game.

## 1. Install

Extract the ZIP into `Chronos\Binaries\Win64` inside the game folder, beside `Chronos-Win64-Shipping.exe`.

## 2. SteamOS / Proton / Winlator

Launch option: `WINEDLLOVERRIDES="winhttp=n,b" %command%`

For Winlator / Wine, add the environment variable `WINEDLLOVERRIDES` with the value `winhttp=n,b`.

## 3. Custom Aspect Ratio

By default the mod uses your screen or the resolution set in the game. To run another size, edit `Width` and `Height` in `[Resolution]` in `LiSDoubleExposure_ARFix.ini`. The game then runs in a borderless window of that size. On macOS the mod always uses the resolution set in the game. You can also change it while the game runs.

## 4. Settings (LiSDoubleExposure_ARFix.ini)

- Multiplier: field of view (1.0 = default, 0.5 to 2.0). You can change it while the game runs.
- ColorFringe: strength of the colour edges at the sides of the picture (1.0 = as on a 16:9 screen, 0 = off for the sharpest picture). You can change it while the game runs.
- FillScreen: menu, pause and loading backgrounds cover the whole screen (default true).
- MaxRatio: how far out the inventory, notices, tips and the saving icon sit on wide screens. 21:9 (default) keeps them easy to see on 32:9 and 48:9, 32:9 = further out, 16:9 = in the middle block, 0 = in the corners of any screen. You can change it while the game runs.
- KeepActive: people at the far sides of an ultrawide screen keep moving (default true).
- FixAim: the game picks the object nearest to the centre of your screen, as on a 16:9 screen (default true).
- Skip: skips the startup logos (default true).

The journal and the collectibles pages keep their 16:9 picture.

If the picture looks blurry while text is sharp, raise Secondary Scale in the game under Settings, Graphics, Advanced Video Settings. The game sets it to 50% by default. A higher value needs a faster graphics card.

The bundled winhttp.dll is from Ultimate ASI Loader. Its MIT license is included in the ZIP and in the repository root.
