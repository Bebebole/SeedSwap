# Installing SeedSwap

> [!WARNING]
> **SeedSwap can brick your console.** It's rare, but it can happen. It runs under kaiHEN, with full
> access to the system, and changes saves and files on the SD card. Use it at your own risk.

> [!CAUTION]
> **Nintendo can ban your console.** Putting games on the HOME menu installs games Nintendo didn't sign
> and patches the system so they start. That is the kind of thing Nintendo bans consoles for. Keep the
> console offline, and use it at your own risk!!

## You need

- A Switch 2 on **firmware 23.0.1** that runs
  **[kaiHEN 20261201.1](https://github.com/ouncebrew/kaihen/releases/tag/20261201.1)**. Start it with
  one of these, following its own steps:
  - rushinz's [seedsow-semi-untethered](https://gitlab.com/rushinz/seedsow-semi-untethered), with
    Seedsow Lullaby.
  - kurumuz's [ns2jb](https://gitlab.com/kurumuz/ns2jb), with SmileBASIC 4 and a computer:
    `node hen.cjs --dir <the unzipped kaiHEN 20261201.1>`.
  - A CivSwitch-based tool, or any other way.
- **`seedswap.nro`** from the [latest release](../../releases/latest). That's all SeedSwap needs.

> **Use only your own games and keys:** dumps of games you own, and the `prod.keys` from your own
> console.

## 1. Install

1. Copy `seedswap.nro` to `SD:/switch/seedswap.nro`.
2. Start kaiHEN. Close the game you started it from, then hold **R** while you start any other game:
   the Homebrew Menu opens. If the game starts as usual the first time, close it and do it again.
3. Open **SeedSwap**. Go to **Saves**, press **Y**, and pick the user you play on (the play user).
   SeedSwap doesn't offer a user whose Seedsow or SmileBASIC 4 save runs the exploit.

Start kaiHEN every time you turn the console on.

## 2. Add games

1. Copy your `prod.keys` to `SD:/switch/prod.keys`.
2. Copy your dumps to `SD:/switch/seedswap/nsp/`, with their updates and DLC. SeedSwap reads `.nsp`,
   `.nsz`, `.xci`, `.xcz` and `.nup`. On a FAT32 card, a dump over 4 GB can be a split folder
   (`game.nsp/00`, `01`, ...).
3. In SeedSwap, open **Convert**, pick the game and press **A**. Its update goes in too.
   - To add a DLC, pick it and press **A**. A game can have up to 100. Press A again to remove one.
   - To add all of a game's DLC at once, pick one of its DLC, press **A**, then **X**. Afterwards
     SeedSwap offers to delete the DLC dumps. Keep them if you'll update the game here later.
4. In **Library**, press **-** and pick a host: Seedsow, or any installed game (pick it under the
   hosts to add it). If the play user has no save in that game yet, start it from HOME once first.
5. Pick a game and press **A**. Then start the host from HOME, on the play user.

Each game keeps its own save. A game in a host uses that host's save, so start the host only on the
play user. On the user whose Seedsow save runs the exploit, the game would use that save.

To delete a game from the library, pick it in **Library** and press **Y**.

## 3. Put a game on the HOME menu

This installs a game on the SD card with its own HOME icon, so you start it from HOME instead of
through a host. Read the ban warning at the top first.

1. Copy the game's dump to `SD:/switch/seedswap/nsp/`, with its update if you have one, and your
   `prod.keys` to `SD:/switch/prod.keys`.
2. In SeedSwap, open **HOME**, pick **Add a game to HOME** and choose the dump. Choose its icon: the
   dump's own, one downloaded from Nintendo's store, or a picture from `SD:/switch/seedswap/icons/`. For a
   .nup you can also type a name or download it. Then check the name, version and size and press **A**.
3. The first time, SeedSwap puts its kaiHEN plugin on the SD card and asks you to restart. Restart,
   start kaiHEN, open SeedSwap and do step 2 again.
4. Start the game from HOME.

- It starts only while kaiHEN runs. After every restart, start kaiHEN and open SeedSwap once, then start
  the game.
- It has its own save, separate from the copy in SeedSwap's library.
- If a new icon doesn't show on HOME, add the game again with the dump's own icon (**X** on the icon row).
- To take it off HOME, pick it in **HOME**, choose **Remove from HOME**. Its save is kept.
- If HOME keeps asking to update it, choose **Hide the update notice**. **Y** on the HOME page undoes
  that.
- Games you put on HOME with SeedSwap 1.1.0 or older: take them off HOME and add them again.

## 4. Mods

1. Put each mod in `SD:/switch/seedswap/mods/<title id>/<mod name>/`, laid out as for Atmosphère:
   `romfs/`, `exefs/` and `exefs_patches/`.
2. In SeedSwap, open **Mods**. Press **A** to turn a mod on or off, then **X** to build them into the
   game.

## Where SeedSwap keeps its files

| Folder | What |
|---|---|
| `SD:/switch/seedswap/` | your dumps (`nsp/`), games, saves, backups, mods and HOME icons (`icons/`) |
| `SD:/config/seedswap/` | `config.ini` and `log.txt` |

A card that has an `SD:/seedswap/` folder from an older SeedSwap keeps everything there. Use
`SD:/seedswap/nsp/` and `SD:/seedswap/mods/` in the steps above.

## Updating

- **New SeedSwap:** copy the new `seedswap.nro` to `SD:/switch/seedswap.nro`.
- **From 1.1.0 or older:** SeedSwap no longer has a Seedsow save, loader or SmileBASIC command of its
  own. Start kaiHEN 20261201.1 with rushinz's seedsow-semi-untethered (update your Seedsow save with its
  uploader, as its README says) or with ns2jb. On its first start, SeedSwap deletes its old loader's
  files and shows what it deleted. Your games, saves and hosts stay.

Don't install system updates: kaiHEN needs firmware 23.0.1.

## Problems

| Problem | Fix |
|---|---|
| The Homebrew Menu doesn't open | kaiHEN isn't running. Start it first, then hold **R** while you start a game. |
| "kaiHEN's LayeredFS isn't on" | Use kaiHEN 20261201.1. `SD:/kaihen/layeredfs/status.txt` says why it's off. |
| A game finds no save | Start the host on the play user. |
| A game on HOME doesn't start | After a restart, start kaiHEN and open SeedSwap once first. Added with SeedSwap 1.1.0 or older? Add it again. |
| Black screen and the console stops after you put a game on HOME with SeedSwap 1.3.0 | On a PC, delete `SD:/kaihen/plugins/seedswap-sig.nso` and copy SeedSwap 1.3.1 to the SD card. |
| "Games on HOME need kaiHEN 20261201.1 or newer" | Update kaiHEN to 20261201.1, then restart. |
| A dump doesn't convert | SeedSwap says why. The **Log** page has details. |
