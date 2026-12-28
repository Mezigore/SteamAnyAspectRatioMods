# DRAGONS-DOGMA-2-Any-Aspect-Ratio-and-FOV

[![GitHub](https://img.shields.io/badge/GitHub-TLin--Y-181717?style=for-the-badge&logo=github&logoColor=white)](https://github.com/TLin-Y/SteamAnyAspectRatioMods) [![Support on Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20me-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/lin66961)

![Dragon's Dogma 2 at 4:3, 16:10 and 48:9](https://raw.githubusercontent.com/TLin-Y/SteamAnyAspectRatioMods/main/Dragons%20Dogma%202/demo.jpg)

The game fills the whole screen with no black bars, from 4:3 up to ultrawide and triple-monitor setups. The mouse and menus line up, and cutscenes fill the screen too. On screens narrower than 16:9 the HUD moves to the screen edges.

Why?
- REFramework is incompatible with ARM64EC containers and can crash when its x86 instrumentation is dispatched. This mod applies aspect-ratio and FOV fixes without relying on REFramework.

## 1. Install

Extract the ZIP into the game folder, beside `DD2.exe`.

Updating from 1.0.1 or older: the loader is now `winhttp.dll`. The mod renames its old `dinput8.dll` to `dinput8.dll.old` the first time the game starts. REFramework's `dinput8.dll` is not touched.

REFramework can stay installed. When its Ultrawide fix is on, this mod leaves the aspect ratio and FOV to REFramework. Restart the game after you change that option. On screens narrower than 16:9, REFramework crops the sides, so turn its Ultrawide fix off there to see the full width.

## 2. SteamOS / Proton / Winlator

Launch option: `WINEDLLOVERRIDES="winhttp=n,b" %command%`

With REFramework: `WINEDLLOVERRIDES="winhttp,dinput8=n,b" %command%`

For Winlator / Wine, add the environment variable `WINEDLLOVERRIDES` with the value `winhttp=n,b`.

## 3. Custom Aspect Ratio

By default the mod uses the in-game resolution, so choose your screen resolution in the game (Steam Deck: 1280x800).

For a resolution the game does not offer, edit `Width` and `Height` in `[Resolution]` in `DD2_ARFix.ini`. The game then runs in a borderless window of that size. Set `Borderless = false` to keep window borders, or both sizes back to 0 for the in-game resolution.

## 4. Settings (DD2_ARFix.ini)

- FOVScale: field of view (1.0 = default).
- AlignToEdges: on screens narrower than 16:9, moves the HUD (health bars, notices, map title) to the screen edges.
- DisableVignette: removes the dark screen corners.

The bundled winhttp.dll is from Ultimate ASI Loader. Its MIT license is included in the ZIP and in the repository root.
