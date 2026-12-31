# Yakuza Kiwami: DragonTweak with the talk bars fix

[![GitHub](https://img.shields.io/badge/GitHub-Mezigore-181717?style=for-the-badge&logo=github&logoColor=white)](https://github.com/Mezigore/yakuza-kiwami-talk-bars) [![Codeberg](https://img.shields.io/badge/Codeberg-Lyall-2185D0?style=for-the-badge&logo=codeberg&logoColor=white)](https://codeberg.org/Lyall/DragonTweak) [![Patreon](https://img.shields.io/badge/Patreon-Support%20Lyall-F96854?style=for-the-badge&logo=patreon&logoColor=white)](https://www.patreon.com/Wintermance) [![Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20Lyall-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/W7W01UAI9)

This package is for **Yakuza Kiwami** (the 2025 version) only. It combines DragonTweak 0.0.6 by Lyall with the talk bars fix 1.0 by Mezigore. Cutscenes and story conversations fill the whole screen.

## Install

1. Extract the zip into `Yakuza Kiwami R\runtime\media`, beside `startup.exe`.
2. On SteamOS / Winlator, set this launch option: `WINEDLLOVERRIDES="dinput8=n,b" %command%`

## Settings

Edit `DragonTweak.ini`:
- `AllScenes`: `true` in this package, so the bars are off everywhere. Set it to `false` for DragonTweak's own default.
- `[Intro Skip] Enabled`: skips the intro logos.

The talk bars fix has no settings. To turn it off, delete `YakuzaTalkBars.asi`.

## Notes

- Pre-rendered videos keep their bars, because the video files are 16:9.
- Made for game version 2.13. If a game update changes the code, the talk bars fix does nothing and says so in `YakuzaTalkBars.log`.
