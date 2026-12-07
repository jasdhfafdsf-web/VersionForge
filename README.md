# VersionForge

<img src="icon.jpg" alt="VersionForge icon" width="128" align="right">

A Switch 2 homebrew app for kaiHEN that downgrades installed games to version 1.0.0 and puts their updates back later. It works with both Switch 2 games and Switch games installed on the console.

- **Downgrade to 1.0.0:** saves the installed update to your SD card, removes it, and lets the game start on 1.0.0 without the "update required" prompt.
- **Restore an update:** reinstalls a saved update from your SD card.
- **Install an update from your PC:** installs an update `.nsp` file, or its unzipped folder, copied to the SD card.
- **Let this version start:** clears the "update required" prompt for a game that was already downgraded some other way.
- **Hide the update notice:** stops the "A new update is available" message when a downgraded game starts, by editing Nintendo's version list on the console. Offered right after a downgrade.

## Screenshots

<table>
  <tr>
    <td align="center"><img src="docs/screenshots/home.png" alt="Game list with versions and status"><br><sub>Your games, with their version and status</sub></td>
    <td align="center"><img src="docs/screenshots/confirm.png" alt="Downgrade summary before confirming"><br><sub>What a downgrade will do, before anything changes</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="docs/screenshots/progress.png" alt="Saving the update to the SD card"><br><sub>Saving the update to your SD card</sub></td>
    <td align="center"><img src="docs/screenshots/done.png" alt="Downgrade finished"><br><sub>Back on 1.0.0 and ready to play</sub></td>
  </tr>
</table>

## Requirements

- A Switch 2 running kaiHEN (VersionForge is a Switch 2 homebrew app and doesn't run on the original Switch)
- Enough free space on the SD card for the update you remove (VersionForge checks before it starts)

## Install

1. Download `VersionForge.nro` from the [latest release](../../releases/latest) and copy it to `/switch/` on your SD card.
2. Start the homebrew menu through kaiHEN and open VersionForge.

## Use

1. Pick a game from the list. The **Status** column shows whether it has an update installed, has been downgraded, or asks for an update before it starts.
2. Choose **Downgrade to 1.0.0**, read the summary, and press **A**.
3. To go back to the update later, open the same game and choose **Restore update**.

The game kaiHEN is running through can't be changed while it's in use. To change that game, start kaiHEN from a different one.

## Install an update from your PC

1. Copy the update's `.nsp` file to `sdmc:/VersionForge/updates/` on your SD card. An unzipped update works too: copy the whole folder (the one holding the `.nca`, `.cnmt.nca`, `.tik` and `.cert` files) into `sdmc:/VersionForge/updates/`.
2. Open VersionForge, pick the game and choose **Install update from SD card**.

The game's row shows **Update files** when VersionForge has found one. `.nsz` files don't work; use the `.nsp`. The file on the SD card is kept, so delete it once the update is installed.

## Good to know

- **Back up your saves first.** Save data made with a newer version may not load on 1.0.0. JKSV can back them up.
- **Saved updates** are stored in `sdmc:/VersionForge/backups/`, one folder per game. Each one is the full update, so they can be large. Delete a game's folder there to free the space once you no longer need that update.
- **Upgrading from 2.0.x:** backups in the old `sdmc:/switch/VersionForge/backups/` folder are moved to the new folder automatically the first time you open 2.1.0.
- **If a game still asks for an update** after downgrading, restart the console. If it keeps asking, open the game in VersionForge and choose **Let this version start**.
- **Playing with the newer update again** makes the console require it again. Downgrading again clears it.
- **"A new update is available"** is Nintendo's normal update offer, not a block: **Start Software** starts the game as it is. **Hide the update notice** stops the message by telling the console the installed version is the newest. Only that game's entry in the version list changes, and the original list is saved to `sdmc:/VersionForge/version_list_backup.bin` first. Connecting to Nintendo's servers may bring the notice back; hide it again when that happens. Turning off automatic software updates in System Settings keeps the console from downloading the update again by itself.
- **Some games are blocked by Nintendo's blacklist** below a certain update (Tears of the Kingdom, for example). VersionForge shows this as **Blacklisted** and warns you before a downgrade, but it can't change the blacklist itself. Clear the game's entry with a blacklist tool so 1.0.0 can start.
- **Files not found** means VersionForge can't find the game in system memory, on the SD card or on a game card. Insert the game card, or download an archived game again, and reopen VersionForge.

## How it works

A downgrade copies the update's content and metadata to the SD card, then removes the update from the console's content database and the game's application record. A restore reverses that.

The console also remembers the highest version each game has been played with and refuses to start older versions. VersionForge resets that value with the same system command that Goldleaf, DBI, and [reset-launch-version](https://github.com/cainan-c/reset-launch-version) use.

## Build

Install devkitPro and [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), then run:

```sh
make
```

The output is `VersionForge.nro`.

## Credits

- [stb_truetype](https://github.com/nothings/stb) by Sean Barrett (public domain), for text rendering
- [reset-launch-version](https://github.com/cainan-c/reset-launch-version) by cainan-c (MIT), for the launch version reset approach
- Built with ounce-devkit and libnx

## License

VersionForge is made by Amalox and released under the [MIT license](LICENSE).
