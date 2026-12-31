# AFTERIMAGE-Any-Aspect-Ratio-Responsive-Controls

[![GitHub](https://img.shields.io/badge/GitHub-TLin--Y-181717?style=for-the-badge&logo=github&logoColor=white)](https://github.com/TLin-Y/SteamAnyAspectRatioMods) [![Support on Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20me-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/lin66961)

![Afterimage at 4:3, 16:10 and 48:9](https://raw.githubusercontent.com/TLin-Y/SteamAnyAspectRatioMods/main/Afterimage/demo.jpg)

The game fills the whole screen with no black bars, from 4:3 up to ultrawide and triple-monitor setups. This includes the bars in cutscenes. 4:3 screens see more above and below, wider screens see more at the sides. The controls are also more responsive: no more sliding, shorter waits between actions, and a real dash jump.

## 1. Install

Extract the ZIP into `Afterimage/Binaries/Win64`, beside `Afterimage-Win64-Shipping.exe`.

## 2. SteamOS / Proton / Winlator

Launch option: `WINEDLLOVERRIDES="winhttp=n,b" %command%`

For Winlator / Wine, add the environment variable `WINEDLLOVERRIDES` with the value `winhttp=n,b`.

## 3. Custom Aspect Ratio

In the game, set Display to borderless under Options, Video. The game then fills your screen. To run another size, edit `Width` and `Height` in `[Resolution]` in `Afterimage_ARFix.ini`. 0 = the resolution set in the game.

## 4. Settings (Afterimage_ARFix.ini)

You can change these while the game runs, except Skip.

- Multiplier: field of view (1.0 = default, 0.5 to 2.0).
- StopAtRoomEdges: some rooms have nothing beside them. On ultrawide screens the picture ends there in black instead of showing empty sky (default true).
- MaxRatio: how far out the health bar and other corner displays sit on wide screens. 21:9 (default) keeps them easy to see on 32:9 and 48:9, 0 = at the edges of any screen.
- Fill: removes the black bars in cutscenes (default true).
- Skip: skips the startup logos (default true).

### Controls

These are on by default and make the game a little easier. For the original controls, set QuickStop and QuickActions to false.

- QuickStop: stop at once when you let go, instead of sliding (default true).
- QuickActions: your next move or attack starts as soon as the last hit is over, and you can jump at any moment of a dash (default true). Works with swords, daggers, great swords, scythes and katanas. Other weapons and special moves keep their original timing.
- DashJump: how far a jump out of a dash goes (0.9 = default, about the original distance but faster, 0.7 to 1.3). Needs QuickActions.

The bundled winhttp.dll is from Ultimate ASI Loader. Its MIT license is included in the ZIP and in the repository root.
