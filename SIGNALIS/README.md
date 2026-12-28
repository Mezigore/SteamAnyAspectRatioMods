# SIGNALIS-Any-Aspect-Ratio

[![GitHub](https://img.shields.io/badge/GitHub-TLin--Y-181717?style=for-the-badge&logo=github&logoColor=white)](https://github.com/TLin-Y/SteamAnyAspectRatioMods) [![Support on Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20me-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/lin66961)

![SIGNALIS at 4:3, 16:10 and 48:9](https://raw.githubusercontent.com/TLin-Y/SteamAnyAspectRatioMods/main/SIGNALIS/demo.jpg)

Runs the game at any resolution and aspect ratio without black bars. Menus, the inventory, the map and the UI stay in a centered 16:9 area.

SIGNALIS only draws the room you are in, on a black background. So a bigger screen does not show more of the world: you get more black around the room. To use the space, my mod adds AutoZoom: each time you enter a room it zooms in until the room fills the screen, without cutting anything off. On screens wider than 16:9 it fills the height.

## Install

Extract `SIGNALIS_ARFix.asi`, `SIGNALIS_ARFix.ini`, and `winhttp.dll` into the game folder (beside `SIGNALIS.exe`).

## SteamOS / Winlator

Add the launch option:

```text
WINEDLLOVERRIDES="winhttp=n,b" %command%
```

## macOS

The mod needs the Windows version of the game. On macOS Steam with NotProton: Properties > Compatibility > pick a CrossOver version. Windows Steam in CrossOver or CrossOver Preview already runs the Windows version. CrossOver Preview (CrossArch, not Wine) needs no Wine DLL override. With NotProton or a CrossOver bottle, the AnyAspectRatio desktop app sets it on Apply.

## Settings

Edit `SIGNALIS_ARFix.ini`:

```ini
[Resolution]
Width = 1
Height = 1

[View]
Zoom = 1.0
AutoZoom = true
AutoZoomKey = F9
AutoZoomOut = auto

[Intro]
Skip = true
```

- `Width`, `Height`: `1` uses the resolution you pick in the game's own settings. The game starts at 16:9, so pick your screen's resolution there once. Or write your own here, for example `1280` and `800`. On macOS the mod always uses your screen size
- `Zoom`: how much of the world you see, 0.5 to 2.0. Above 1.0 shows more. Menus keep their size. For the same wider view in every room, use for example `Zoom = 1.33` with `AutoZoom = false`
- `AutoZoom`: small rooms are shown larger so they fill the screen. Nothing of the room is cut off. Press **F9** in game to switch it on or off
- `AutoZoomKey`: the key for that, `F1` to `F24`, or `None`
- `AutoZoomOut`: rooms that are a little too big for the screen are shown as a whole: the view zooms out by up to 25% and the camera stays still. `auto` does this on ultrawide screens only, `true` on every screen, `false` never
- `Skip`: skip the logos and warnings at startup and go straight to the title screen

On ultrawide screens, 3D cutscenes use up to 21:9 and the drawn ones stay at 16:9, because the game has no picture beyond that. Changes apply while the game is running, except `Skip`.

Co-author since 1.1.0: [khazar321](https://next.nexusmods.com/profile/khazar321), who made the sharp menus on 21:9, the black menu sides and many other fixes ([GitHub](https://github.com/Khazar321)).
