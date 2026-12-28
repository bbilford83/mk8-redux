# MK8 Redux 0.2.0

Android, the GamePad's screen, square screens and a lot of fixes.

## Updating from 0.1.0

Download `mk8-redux-handheld-0.2.0-aarch64.zip` below and unzip it into your ports
folder, over what's there. Your game and saves stay. The next start takes longer, it
makes a few things again. Save in the game before you update, save states from 0.1.0
don't load in 0.2.0.

With the kit: open it, click **Update to 0.2.0**, then copy `MK8 Redux` and
`MK8 Redux.sh` over the old ones.

**This is the last time you have to do that by hand.** From now on MK8 Redux tells you
when a new version is out and updates itself, if you let it and the device is online.

## New

- **Android**: one app that sets the game up and plays it.
- **Bottom screen**: the GamePad's screen on the RG DS's bottom screen, with touch. You can
  also swap the two. It's in the settings, and off at first.
- **Square screens**: the view fills a 1:1 screen without stretching. I don't have a
  handheld with one, so please tell me how it looks.
- **OpenGL ES**, for handhelds without Vulkan. It works, but it's slow and some
  effects are missing.
- **Overlay**: frame rate, temperature, battery and clock, each with its own switch.

## Faster and steadier

- The graphics driver does less work for each thing it draws.
- The R36S needs a lot less memory. In 0.1.0 the game could close itself in the middle of a cup.

## Fixed

- Broken pictures on the R36S that stayed for the rest of the race.
- Flickering headlights in tunnels.
- The background of the character and kart selection flickers less, it isn't all gone.
- A crash in the menus on handhelds that draw with OpenGL ES, like the RG CubeXX.
- **Preparing shaders** could stop right away on some systems, so the first races stuttered.
- If it doesn't start, mk8rlog.txt should say why now.
- `MK8 Redux` can be copied to another handheld as it is.

The R36S is still at a very early stage, see the
[known issues](https://github.com/whovian64/mk8-redux/blob/main/docs/known-issues.md).

If the game crashes or looks wrong, please send your mk8rlog.txt!

Not affiliated with or endorsed by Nintendo.
