# 1000XRESIST-Any-Aspect-Ratio

[![GitHub](https://img.shields.io/badge/GitHub-TLin--Y-181717?style=for-the-badge&logo=github&logoColor=white)](https://github.com/TLin-Y/SteamAnyAspectRatioMods) [![Support on Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20me-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/lin66961)

![1000xRESIST at 4:3, 16:10 and 48:9](https://raw.githubusercontent.com/TLin-Y/SteamAnyAspectRatioMods/main/1000xRESIST/demo.jpg)

The game fills the whole screen with no black bars, from 4:3 up to ultrawide and triple-monitor setups. Exploration, dialogue and cutscenes show the full picture. 4:3 and 16:10 screens see more above and below, wider screens see more at the sides. Speech bubbles stay beside the person who talks, and menus stay in the middle.

## 1. Install

Extract the ZIP into the game folder, beside `1000xRESIST.exe`.

## 2. SteamOS / Proton / Winlator

Launch option: `WINEDLLOVERRIDES="winhttp=n,b" %command%`

For Winlator / Wine, add the environment variable `WINEDLLOVERRIDES` with the value `winhttp=n,b`.

## 3. Custom Aspect Ratio

Select your screen's resolution in the game under Settings, Display. Full screen always fills your screen: with a 16:9 resolution the game keeps its height and takes the shape of your screen. To run another size, edit `Width` and `Height` in `[Resolution]` in `1000xRESIST_ARFix.ini`. The game then runs in a borderless window of that size. On macOS the mod always uses the resolution set in the game.

## 4. Settings (1000xRESIST_ARFix.ini)

You can change these while the game runs, except Skip. The default values keep the original look of the game.

- Multiplier: field of view (1.0 = default, 0.5 to 2.0).
- MaxRatio: how far out the date display, notices and tips sit on wide screens. 21:9 (default) keeps them easy to see on 32:9 and 48:9, 16:9 = in the middle, 0 = at the edges of any screen.
- Skip: skips the startup logos (default true).

### Picture

The game has no options for these. For clean edges set ColorFringe and Vignette to 0. For smoother edges set AntiAliasing to TAA.

- ColorFringe: colour edges at the sides of the picture (1.0 = as on a 16:9 screen, 0 = off, up to 2.0).
- Vignette: dark corners (1.0 = default, 0 = off).
- LensDistortion: bent picture in some story scenes (1.0 = default, 0 = off).
- DepthOfField: blur in front of and behind the focus (default true).
- Bloom: glow around bright areas (1.0 = default, 0 = off, up to 2.0).
- FilmGrain: noise in a few story scenes (1.0 = default, 0 = off, up to 2.0).
- AntiAliasing: smooth edges. Default = the game's own weak setting, TAA = smoothest, SMAA = a little smoother and very clear, FXAA = fastest, Off.
- Sharpness: sharper picture (0 = default, up to 3.0). Works with Default and TAA.

Some story scenes use these effects on purpose. The settings change those scenes too.

![What each setting does](https://raw.githubusercontent.com/TLin-Y/SteamAnyAspectRatioMods/main/1000xRESIST/graphic.jpg)

The bundled winhttp.dll is from Ultimate ASI Loader. Its MIT license is included in the ZIP and in the repository root.
