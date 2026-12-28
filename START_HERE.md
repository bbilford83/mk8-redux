# Start here

MK8 Redux doesn't come with the game. You use your own Mario Kart 8, and it gets
rebuilt for your handheld before you can play it. If you know Pocket Native, it
works the same way.

## What you need

- A Linux handheld: an Anbernic RG DS with BananaOS is what I play on. An R36S or
  a similar one works too, but please read [this](#r36s-and-similar-handhelds)
  first. The download is the same for all of them. For Android there is an app, see
  [C](#c-on-android).
- Your own Mario Kart 8 for the Wii U, dumped from your own console: a `.wua`
  file, or a folder with `code` and `content` in it. It has to be the US version
  without updates.
- About 6 GB free on the handheld's card, besides your game's own file.

## Pick your way

| You set it up on | Steps |
|---|---|
| the handheld itself | [A](#a-on-the-handheld) |
| a PC with Windows or Linux, which is faster | [B](#b-on-a-pc) |
| an Android phone or handheld, to play on it | [C](#c-on-android) |

If you're not sure, take A. If you already have MK8 Redux, you can go right to
[updating](#updating) or [when something goes wrong](#if-something-goes-wrong).

## A. On the handheld

1. Download `mk8-redux-handheld-*version*-aarch64.zip` from the
   [latest release](https://github.com/whovian64/mk8-redux/releases/latest).
   It's under Assets.
2. Put the handheld's SD card in your PC and open its ports folder. It's in a
   different place on each system, [this table](#the-ports-folder) has them.
3. Unzip the download right into the ports folder. You should see these two in it
   now:
   ```
   MK8 Redux
   MK8 Redux.sh
   ```
   If they ended up in a folder named like the zip, move them out of it.
4. Copy your game into `MK8 Redux/roms`. It should look like this now:
   ```
   ports/MK8 Redux.sh
   ports/MK8 Redux/engine/
   ports/MK8 Redux/roms/Mario Kart 8.wua
   ```
   The file can have any name. For a dumped folder, put the whole folder in `roms`.
   The ports folder itself is fine too, or a `wiiu` folder next to `ports`.
5. Put the card back in the handheld and start it.
6. Open **MK8 Redux** under Ports. If you can't find it, see
   [this](#if-mk8-redux-isnt-in-the-list).
7. It finds your game and sets it up. Let it finish. It needs 20% battery or a
   charger, and you can stop it with B: next time it goes on from there.

With a `.wua` this took about 15 minutes on my RG DS, most of it unpacking the game,
so it depends on your card. An R36S needs a good while longer.
It's only once, then the game starts by itself and later starts go right to it.

Your game's file is only read, never changed. You can delete it from `roms`
after, but keep it somewhere: an update may need it again.

Now go to [your first race](#your-first-race).

## B. On a PC

You don't need to install anything else for this, just have about 5 GB free. There's
no Mac version of the kit yet, use A then.

1. Download the kit from the
   [latest release](https://github.com/whovian64/mk8-redux/releases/latest).
   It's under Assets: `MK8_Redux_Kit-*version*-x86_64.exe` for Windows, or
   `MK8_Redux_Kit-*version*-x86_64.AppImage` for Linux.
2. Open it. It sets itself up the first time.
   - If Windows says it protected your PC, click **More info**, then **Run
     anyway**.
   - If nothing happens on Linux, right-click the file, open Properties and
     tick "Allow executing file as program".
3. Drop your game on the window, or use **Add game…** for a `.wua` file and
   **Add a dumped folder…** for a folder.
4. Click **Build** and let it finish. My PC takes less than a minute.
5. Click **Open the build folder**. You should see `MK8 Redux` and `MK8 Redux.sh`
   in it.
6. Put the handheld's SD card in your PC and copy both into the card's
   [ports folder](#the-ports-folder).
7. Put the card back in the handheld and start it.
8. Open **MK8 Redux** under Ports.

Now go to [your first race](#your-first-race).

## C. On Android

**This is new and hasn't been tried on many devices.** It needs Android 11 or
newer, a 64-bit ARM chip and about 6 GB free, besides your game's own file.

1. Download `mk8-redux-android-*version*.apk` from the
   [latest release](https://github.com/whovian64/mk8-redux/releases/latest) and
   open it. Android asks whether your browser or file manager may install apps.
2. Open **MK8 Redux** and tap **Choose .wua file**. For a dumped folder tap
   **Choose dumped folder**; Android then asks you to let the app manage all files.
3. Let it finish. You can use other apps meanwhile, a notification shows how far it is.
4. Tap **Play**.

A gamepad works as on the handhelds. Without one there are buttons on the
screen: the stick is where your left thumb comes down. **Back**, or **Menu** on
the screen, opens the menu. Leaving the app opens it too, so the game waits.

Shaders are still finished while you play, so the first time on each track
stutters. The app keeps them for the next time.

Saves, save states and `log.txt` are in `Android/data/io.github.mk8redux/files`,
which a PC can read over USB. When a new version is
out, the app's first page has an **Update** button. The first time, Android asks
you to allow MK8 Redux to install apps. You can also open the new version's
`.apk` yourself. If you uninstall the app, Android asks whether to keep its data: that's your saves and the game.

## The ports folder

| System | Folder on the card |
|---|---|
| BananaOS | `roms/ports` |
| ArkOS and similar | `roms/ports`, or `roms2/ports` with two cards |

I've only tested BananaOS on the RG DS and ArkOS on the R36S. On other systems,
use the folder your other ports are in, and tell me if it works.

### If MK8 Redux isn't in the list

1. Restart the handheld. New games only show up after that.
2. Check that `MK8 Redux` and `MK8 Redux.sh` are right in the ports folder, next
   to each other, and not in another folder in it.
3. On ArkOS, turn on **Scan Ports folder on boot** (Start > UI Settings). It's
   off by default.

## What goes where

```text
MK8 Redux.sh       starts the game
MK8 Redux/
  roms/            put your Mario Kart 8 in here
  saves/           your saves, save states and settings
  game/            your game, unpacked and rebuilt
  shaders/         the game's shaders
  engine/          MK8 Redux itself, an update replaces this folder
  mk8rlog.txt      what happened in the last start
```

`game`, `shaders`, `saves` and the log show up after the first start.

## Your first race

The first time the game starts, it shows "Preparing shaders" and a bar. That
takes about 3 minutes on the RG DS and longer on an R36S. Let it finish
once. It comes up again after an update.

- Tap FN to pause and open the menu, or press L3 and R2 together if you don't
  have an FN button.
- FN + Start quits (L3 + Start without FN). Save states and the game's own saves
  are kept.

A few settings to play around with:

- **Settings > Frame cap** is 60 fps by default. 30 keeps the handheld cooler.
- **Settings > Racers** is the one to try first if a track is too slow.
- **Settings > Resolution** has your screen's own size and two smaller ones.

[Settings](docs/settings.md) has the rest.

## R36S and similar handhelds

**This is at a very early stage. It's slow and unstable, and it can crash or
freeze the whole handheld.** If it freezes, hold the power button until it turns
off. Save anything you have open in other games first.

- Races average about 18 to 26 fps for now, and the game itself slows down too when it gets busy.
- 1 GB of memory is barely enough. Whole cups got to the end in my last tests, but it
  can still run out and close itself. Restart it between cups, and save often.
- It needs about 500 MB more free on the card than the RG DS, while you play.
- Similar handhelds, so others with the same RK3326 chip, aren't tested at all.
- It starts with lower settings. **Settings > Racers > 8** helps the most.

You don't have to pick anything for it, MK8 Redux sees what it runs on. If you try
it, please tell me how it goes!

## Updating

If the handheld is connected to the internet, **MK8 Redux** looks for a new
version on GitHub while you play. The next time you open it, it asks: **A**
updates, **B** asks again next time and **X** skips that version. Your game,
saves and settings stay. This works from version 0.2.0 on.

Without internet, or from 0.1.0:

1. Download the new `mk8-redux-handheld-*version*-aarch64.zip` and unzip it right
   into the [ports folder](#the-ports-folder), over what's there. Your saves stay.
2. Open **MK8 Redux**. If something has to be made again, it does that first. It asks
   for your game's file if it needs it and it's gone.

With the kit: open it, click **Update to *version***, then copy `MK8 Redux` and
`MK8 Redux.sh` over the old ones.

Save in the game first, save states from an older version don't load in a new
one.

## If something goes wrong

- **The game doesn't start:** look at `mk8rlog.txt` in the `MK8 Redux` folder. If a
  file is missing, its name is in there. If it starts but crashes later, a file
  may not have been copied completely, so copy the folder again.
- **"Game not found":** the file has to end in `.wua`, or the
  folder has to have `code` and `content` in it. Other formats don't work.
- **It says this version of the game doesn't work:** your game is from another region
  or has an update in it. That won't work for now.
- **It says something is damaged or isn't copied completely:** copy that onto the card
  again, and eject the card before you take it out.
- **Things are missing or black:** play the track once more. If they're still
  missing, please report it.
- **It gets slower after a while:** the handheld slows itself down when it gets
  hot. A lower frame cap gives it less to do.

The [known issues](docs/known-issues.md) have more.

If a game crashes or looks wrong, please send your `mk8rlog.txt`, in a
[GitHub issue](https://github.com/whovian64/mk8-redux/issues) or on
[Discord](https://discord.gg/fZ7Q9hmWCd)! After a restart it's called
`mk8rlog.last.txt`.
