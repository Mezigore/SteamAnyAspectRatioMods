# How to use the Steam Deck plugin

The AnyAspectRatio plugin finds your games, installs their mods and sets everything up with one tap. It works on the Steam Deck, any PC with SteamOS, and DroidDeck, including games on the microSD card.

Not installed yet? Follow the [install steps](../AnyAspectRatioDecky/README.md#install) first.

The plugin has three tabs. **Games** lists your games in groups, **Mods** shows every mod and its author, and **Settings** has the options:

![The Games, Mods and Settings tabs](../resources/plugin-overview.jpg)

## Turn on a mod

1. Press the **…** button, open the plug icon, then **AnyAspectRatio**.
2. Your supported games appear by themselves.
3. Press the title of a group, such as **Steam**, to open or fold it.
4. Turn on the switch next to a game.

![The game list in the plugin](./images/plugin-games.jpg)

That's all. The plugin copies the mod files and sets the launch option in Steam. Start the game and set the in-game resolution to your screen's (1280x800 on the Steam Deck).

## Find a game

- Type part of its name into **Filter games by name**.
- The button next to it changes the order: 🕒 shows the newest installed games first, **A-Z** sorts them by name.

## Use the buttons

- **L1 / R1** switch between **Games**, **Mods** and **Settings**.
- **L2 / R2** scroll a page up or down. Hold the button to keep scrolling.
- **B** goes back.

## Change the settings

Press **Edit** on a game to see its settings. Select a value to change it, then press **OK**. It's saved at once.

Each setting has its name on the left and its value in a box on the right. The grey lines explain what it does.

![Editing a mod's settings](./images/plugin-edit.jpg)

To change the screen shape for every game, open **Settings** and set the resolution there.

## Turn a mod off

Turn the switch off. The plugin removes the mod files and the launch option. The game is back to how it was.

## Leave some games alone

Open **Settings > Excluded games > Choose games** and switch on the games the plugin should never touch. They disappear from the game list.

Mods for games with online play (such as Elden Ring) start excluded. Switch them off in this list if you want to use them offline.

![Choosing excluded games](./images/plugin-excluded.jpg)

## See all mods

The **Mods** tab lists every supported game with its mod's author and version. The ones that are on in your games come first.

![All supported games in the Mods tab](./images/plugin-mods.jpg)

## New mods and updates

When you open the plugin (or its **Games** tab), it gets new mods and updates and checks your games by itself. You'll see a short yellow bar while it works.

When a mod you use has an update, its game moves to the **New version** group at the top. Press **Update** on its card, or **Update all mods** for all of them. If you changed the mod's settings, the plugin first shows which ones go back to their defaults.

## A yellow message on a game

Yellow means that the game needs something from you first, for example **Read Readme**.

**Native Linux build detected** means the game runs its Linux version, but the mod is for the Windows version. In Steam, open the game's **Properties > Compatibility**, choose a Proton version, then open the **Games** tab again.

## More

[Every setting explained](./advanced-settings.md): offline use, game folders, your own mod zips and what each group and colour means.
