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
- **Tilt steering.**
- **Your Miis.** Their faces are left out.
- **Other versions of the game**, with an update, DLC or from another region.

## Picture and sound

- Reverb is missing, and so are the sounds from the GamePad's speaker.
- Movies have no sound. The menu's movie and the two in the credits are black.
- Distant karts are simpler, and they are worked out less often. The crowd, confetti
  and snow can be turned off or on in the [settings](settings.md).
- Handhelds without Vulkan use OpenGL ES. That's new and slow, reflections and
  save states are missing, and headlights are wrong on some tracks.
- In the menus, a faint darker strip can show at the top and bottom of a taller screen.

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
- It can run out of memory, and then the game closes itself. Whole cups got to the
  end in my last tests, but I haven't played several in a row. Restart the game
  between cups.
- It uses up to about 500 MB on the card as extra memory while you play. Keep that free.
- Races average about 18 to 26 fps. The game itself slows down too when it gets
  busy, most of all at race starts. A lower resolution or a frame cap doesn't help
  yet, but fewer **Racers** does.
- It gets hot: after a minute or two mine is at 80 °C and slows its processor down by a third.
  Undervolting may help significantly.
- The start of a race takes a while to get going, most of all the first time on a
  track.
- The background of the character and kart selection can still flicker a little.
- Only an R36S with ArkOS was tested, no other handheld with the same chip.

## Setting up

- Stopping it while it builds shaders starts that step again. Unpacking goes on where
  it was.
- It only takes a `.wua` file or a dumped folder. Other formats aren't found.

## Not tested

- Battle and Time Trials.
- Sleep and closing the lid.
- Other systems than the RG DS, ArkOS on the R36S and Android. That includes muOS and
  square screens.
