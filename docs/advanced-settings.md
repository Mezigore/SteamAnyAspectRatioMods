# Every setting explained

You don't need this page to play. The plugin and the app work with their default settings, and the [plugin guide](./steam-deck-plugin.md) and the [app guide](./desktop-app.md) cover everyday use.

The Decky plugin and the desktop app have the same tabs and settings. The pictures show the plugin.

## Settings tab

![The Settings tab from top to bottom](./images/plugin-settings.jpg)

| Setting | What it does |
|---|---|
| **How to use** | A short guide that also works offline. |
| **Language** | Follows Steam's language, or pick one of 31. |
| **Offline mode** | Blocks every internet connection of the plugin. See [Without internet](#without-internet). |
| **Excluded games** | **Choose games** opens the list of your games. The plugin never touches the ones you switch on there. |
| **Default mod INI resolution** | The width and height that a mod gets when you turn it on. The default is 1280x800, the Steam Deck's screen. Mods that follow the in-game resolution ignore it. |
| **Update current** | Writes that width and height into the mods you already turned on. Values set to 0 and all other settings stay as they are. |
| **Game folders** | For games outside Steam. Add a game's folder, or a folder that holds several games. |
| **Plugin update** | Shows your version and looks for a newer one. |

## More settings

Press **More settings** at the bottom of the tab.

![More settings from top to bottom](./images/plugin-more-settings.jpg)

| Setting | What it does |
|---|---|
| **Show manual scan and update buttons** | The plugin looks for new mods and games each time you open it. Turn this on if you want to decide when. The desktop app starts with the buttons shown. |
| **View log** | What the plugin did, for when something goes wrong. Please add it when you [report a problem](https://github.com/TLin-Y/SteamAnyAspectRatioMods/issues). |
| **Mod source (GitHub)** | Where the mod list comes from. Change it only to use a fork or to test another branch. |
| **Local mod archives** | A folder with your own mod zips. Name each zip after its game, for example `Game Name-v1.0.zip`, or put its Steam app ID in brackets. |
| **Reset to defaults** | Resets the resolution, the mod source and the local mod folder. Mods in your games stay. |

The lines at the bottom show how much space the plugin uses and where it keeps its files.

## Without internet

1. Download the offline mods pack from the [latest release](https://github.com/TLin-Y/SteamAnyAspectRatioMods/releases/latest). If it comes in parts, keep them in one folder.
2. Open **Mods > Local files**, press **Import offline mods pack** and pick the file (any part will do).
3. Turn on **Settings > Offline mode**.

**Delete all local files and caches** in the same place frees the space again. It asks what to delete. Your settings and the mods in your games stay.

## What the list tells you

Games are grouped. Press a group's title to fold it.

| Group | Games in it |
|---|---|
| **New version** (yellow title) | The mod has an update, or some of its files are missing. Press **Update**, or turn the switch on if it is off. |
| **Steam** | Games from your Steam libraries. |
| **Custom** | Games found by their `.exe` or in one of your game folders. |

`36/40` next to a title means that 36 of its 40 games have their mod on.

The small line under a game's name:

- **Red:** read this first. **Offline only** means that playing online with the mod can get you banned. **Manual install** means that the plugin can't install this mod for you, and its Readme has the steps.
- **Yellow:** needs something from you, for example **Read Readme** or **Set windowed**.
- **Grey:** good to know, for example **F9 zoom**.

On a game's **Edit** page, `v1.0.0 → v1.1.0` in yellow means that the game still has an older version of the mod. A `?` means that the plugin did not install those files itself.

## Games found by their .exe

Some games are not in your Steam library: a copy from another store that you added to Steam as a shortcut, or a game in one of your game folders. The plugin recognises them by their `.exe`. When many games use the same name, such as `Launcher.exe`, the folder or the shortcut must also be named after the game.

If a game is missing, rename its folder or shortcut to the game's name and open the **Games** tab again.
