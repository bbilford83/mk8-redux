# Known issues

These are from my own testing on an RG DS. If you find something that isn't
here, please tell me and send your `mk8rlog.txt`.

## Speed

- It's not a stable 60 fps. A whole cup averages about 50 on my RG DS. Races
  are 42 to 54 depending on the track, and race starts go lower. The game's speed should stay right.
- The shaders are made on the first start. A race can still need one that wasn't
  made ahead. The game makes it on the side then, and that one thing shows up about
  half a second late. If you skipped the shaders, the first races stutter.
- A few of my earlier test races stopped for 2 or 3 seconds. I never found out
  why, and it didn't come back in over a hundred races after that.
- The RG DS slows itself down when it gets hot, after about half a minute of a
  heavy race.

## Not there yet

- **Online play.** There is none, and the game is told there's no network.
- **More than one player.** Only the handheld's own controls work.
- **Touch, tilt steering and the GamePad's screen.** The RG DS's second screen
  isn't used.
- **Your Miis.** Their faces are left out.
- **Other versions of the game**, with an update, DLC or from another region.

## Picture and sound

- Reverb is missing, and so are the sounds from the GamePad's speaker.
- Movies have no sound. The menu's movie and the two in the credits are black.
- Distant karts are simpler, and they are worked out less often. The crowd, confetti
  and snow can be turned off or on in the [settings](settings.md).
- The PC build draws with OpenGL ES and has faults the handheld doesn't:
  no reflections on karts and roads, wrong headlights on some tracks, no taller
  view and no menu. It's only for testing.

## Frame caps

- 40 and 50 fps don't divide evenly into a 60 Hz screen, so they look less even
  than 30 or 60.

## Save states

- A save state only loads in the exact build that made it. Save in the game too.
- Saving in a race writes about 280 MB, which can take more than half a
  minute. You can keep playing, but don't switch off until it's done.
- Loading one starts the program again and takes a moment.

## R36S and similar

This is at a very early stage. Expect crashes.

- **It can freeze the whole handheld.** That happened in one of my long tests. Hold
  the power button until it turns off, then start it again.
- It can run out of memory, and then the game closes itself. In my last
  test a whole cup got to the end, and it closed while it loaded the next one. Restart
  the game between cups.
- It uses up to about 500 MB on the card as extra memory while you play. Keep that free.
- Races run at about 14 to 23 fps, and the game itself slows down too, to about 80 %
  of its normal speed. A lower resolution or a frame cap doesn't help
  yet, but fewer **Racers** does.
- It gets hot, and then it slows down even more.
- The start of a race takes a while to get going, most of all the first time on a
  track.
- Only an R36S with ArkOS was tested, no other handheld with the same chip.

## Setting up

- Stopping it while it builds shaders starts that step again. Unpacking goes on where
  it was.
- It only takes a `.wua` file or a dumped folder. Other formats aren't found.

## Not tested

- Battle and Time Trials.
- Sleep and closing the lid.
- Other systems than BananaOS on the RG DS and ArkOS on the R36S.
