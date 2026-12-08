# VersionForge

<img src="icon.jpg" alt="VersionForge icon" width="128" align="right">

A Switch 2 homebrew app for kaiHEN that downgrades installed games to version 1.0.0 and puts their updates back later. It works with both Switch 2 games and Switch games installed on the console.

- **Downgrade / remove update:** saves the installed update to your SD card, removes it, and lets the game start on 1.0.0 without the "update required" prompt.
- **Restore saved update:** reinstalls a saved update from your SD card.
- **Install update or DLC from SD card:** installs an update or DLC `.nsp` file, or its unzipped folder, copied from your PC. A newer update replaces the installed older one.
- **Save DLC to SD card:** copies the game's installed DLC to `sdmc:/VersionForge/dlc/`, so **Install DLC from SD card** can put it back later.
- **Install this game from SD card:** installs a digital copy of a game you have, for example a game card game.
- **Install a game:** installs a game the console doesn't have yet (press **X** on the game list).
- **Let this version start:** clears the "update required" prompt for a game that was already downgraded some other way.
- **Hide the update notice:** stops the "A new update is available" message when a downgraded game starts, by editing Nintendo's version list on the console. Offered right after a downgrade.
- **On your SD card** (press **−** on the game list): everything VersionForge keeps on your SD card (saved updates, saved DLC and files from your PC) with its size and whether it's installed. Pick one and press **A** to delete it.
- **Tidy installs:** after installing an update, DLC or game from your SD card, VersionForge asks whether to delete the file, since it isn't needed any more.

**Details** shows the title IDs the game's files use (the game, its update, and its DLC, which all start the same way), installed and saved updates, and whether the console has tickets (licenses) for the game, its update and its DLC. "yes (account)" means the ticket is tied to an account on this console.

Every game has the same menu with all of these. When one can't be used right now it's greyed out, and picking it tells you why and what to do.

**Only for games you own.** Install only games, updates and DLC you bought, or dumped from your own game cards and console. VersionForge is not for piracy, and the install screens say so before anything is installed.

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
2. Choose **Downgrade / remove update**, read the summary, and press **A**.
3. To go back to the update later, open the same game and choose **Restore saved update**.

Press **L** or **R** on the game list to show only some of your games: **Update installed**, **Downgraded**, **Won't start**, **Files on SD card** or **Not installed**. VersionForge opens on the game you used last.

`sdmc:/VersionForge/report.txt` lists every game with its version, title IDs, DLC and what's saved, for reading on a PC. VersionForge writes it each time it starts and closes.

Games you deleted still show up at the bottom of the list as **Not installed**, as long as their save data or a VersionForge backup is still on the console. To put one back, copy its `.nsp` file to `sdmc:/VersionForge/games/`, open it and choose **Install this game from SD card**, or redownload it from the Nintendo eShop. VersionForge keeps the names of the games it has seen in `sdmc:/VersionForge/known_games.txt`, so a game deleted later keeps its name; one deleted before that may show its title ID instead.

To name a game that shows only its title ID (its **Details** screen says which line to add):

1. Put the SD card in your PC (or connect the console over USB) and open `VersionForge/known_games.txt` in a text editor. Create the file if it isn't there.
2. Add a line with the title ID, a space, and the name, for example `0100152000022000 Mario Kart 8 Deluxe`, and save.
3. Open VersionForge again.

A file in VersionForge's `updates`, `dlc` or `games` folder named like `Mario Kart 8 Deluxe [0100152000022000].nsp` gives the game its name too.

The game kaiHEN is running through can't be changed while it's in use. To change that game, start kaiHEN from a different one.

## Install an update or DLC from your PC

1. Copy an update's `.nsp` file to `sdmc:/VersionForge/updates/` on your SD card, and a DLC's `.nsp` file to `sdmc:/VersionForge/dlc/`. VersionForge creates both folders the first time it starts. An unzipped update works too: copy the whole folder (the one holding the `.nca`, `.cnmt.nca`, `.tik` and `.cert` files) into the same folder.
2. Open VersionForge, pick the game and choose **Install update from SD card** or **Install DLC from SD card**.

VersionForge finds the files by their ticket (`.tik` file), or by the title ID in the file or folder name, for example `Game [0100F2C0115B6800].nsp`. The game's screen shows what it found under **On your SD card**. If an older update is installed, a newer one replaces it and the older one is removed.

DLC needs a ticket the console accepts: DLC bought on this console and account works, and so does DLC with a common ticket. If the console refuses a ticket, VersionForge offers to install without it, which works when the license is already on this console. When it's installed, VersionForge asks whether to delete the file from your SD card.

## Save DLC and reinstall it later

1. Open the game in VersionForge and choose **Save DLC to SD card**, then press **A**. Every DLC installed for it is copied to `sdmc:/VersionForge/dlc/`, one folder each, named like `Mario Kart 8 Deluxe [0100152000023001] v0` (the game, the DLC's title ID and its version). The DLC stays installed.
2. To put it back (for example after deleting it in System Settings > Data Management), open the game and choose **Install DLC from SD card**.

No ticket is copied. The console keeps the DLC's license, so the copy reinstalls on the same console; it won't work on another one.

## Install a game from your PC

For a game the console already lists (for example a game card game you want as a digital copy):

1. Copy the game's `.nsp` file, or its unzipped folder, to `sdmc:/VersionForge/games/`.
2. Open VersionForge, pick the game and choose **Install this game from SD card**.

For a game the console doesn't have yet, copy it the same way, then press **X** on the game list and pick it.

Only install games you own. The game is installed to the SD card and shows up on the HOME menu. Dumps of your own game cards work, and so do games bought on this console and account; if the console refuses a file's ticket, VersionForge offers to install without it, which works when the license is already on this console.

## Files VersionForge can't use

The install screens name these when it finds them, with what to do:

- **`.nsz` files** (and folders of `.ncz` files) are compressed. Unpack them on your PC with the nsz tool (`nsz -D "file.nsz"`) and copy the `.nsp` it makes.
- **`.xci` files** are game card images. Convert them to `.nsp` on your PC first.
- **Split files over 4 GB on a FAT32 card** are folders of parts named `00`, `01` and so on. They only work with the folder's archive bit set: on a Windows PC, right-click the folder, choose **Properties > Advanced**, and tick **Folder is ready for archiving**. An exFAT SD card avoids split files altogether.

## Good to know

- **Back up your saves first.** Save data made with a newer version may not load on 1.0.0. JKSV can back them up.
- **Saved updates** are stored in `sdmc:/VersionForge/backups/`, one folder per game, named with its title ID and name, for example `0100152000022000 Mario Kart 8 Deluxe`. Folders that are just a title ID get the name added the next time VersionForge starts; for a game that shows only its title ID, name it in `known_games.txt` first (see above). Each one is the full update, so they can be large. To free the space, press **−** on the game list, pick the saved update you no longer need and press **A** to delete it.
- **Upgrading from 2.0.x:** backups in the old `sdmc:/switch/VersionForge/backups/` folder are moved to the new folder automatically the first time you open 2.1.0.
- **If a game still asks for an update** after downgrading, restart the console. If it keeps asking, open the game in VersionForge and choose **Let this version start**.
- **Playing with the newer update again** makes the console require it again. Downgrading again clears it.
- **Code mods are made for one version.** A mod in `sdmc:/kaihen/contents/<title ID>/exefs/` replaces the game's code, and with any other version the game usually won't start. VersionForge reminds you after a downgrade, restore or update install; rename or delete that folder if the game won't start.
- **"A new update is available"** is Nintendo's normal update offer, not a block: **Start Software** starts the game as it is. **Hide the update notice** stops the message by telling the console the installed version is the newest. Only that game's entry in the version list changes, and the original list is saved to `sdmc:/VersionForge/version_list_backup.bin` first. Connecting to Nintendo's servers may bring the notice back; hide it again when that happens. Turning off automatic software updates in System Settings keeps the console from downloading the update again by itself.
- **Some games are blocked by Nintendo's blacklist** below a certain update (Tears of the Kingdom, for example). VersionForge shows this as **Blacklisted** and warns you before a downgrade, but it can't change the blacklist itself. Clear the game's entry with a blacklist tool so 1.0.0 can start.
- **Not installed** means VersionForge can't find the game in system memory, on the SD card or on a game card: it was deleted or archived, or its game card isn't inserted. Insert the game card, or put the game back (see above), and reopen VersionForge. Updates and DLC can only be added once the game is back.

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
