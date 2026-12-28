# Settings

Press **FN**, or L3 and R2 together, to open the menu. The game stops while it's
open. Every setting has a line of help at the bottom.

What you change is kept in `saves/settings.txt` and goes before the values in
`engine/play.sh`. Delete that file to go back to the defaults.

## In the menu

| Setting | Choices | What it does |
|---|---|---|
| **Resolution** | **Auto**, native, two lower | Rendering resolution. Auto lowers it when needed. On a 640x480 screen: 640x480, 544x408, 448x336 |
| **Aspect ratio** | **Fill**, 16:9 | Fill uses the whole screen. Requires a restart |
| **Frame cap** | **60**, 50, 40, 30 fps | Limits the frame rate. Lower saves battery. Game speed isn't affected |
| **Frame interpolation** | On, **Off** | Smoother motion, slight input lag. See below |
| **Frame skip** | On, **Off** | Skips frames to maintain game speed |
| **Textures** | **High**, Medium, Low | Low saves about 64 MB of memory. Requires a restart |
| **Shadows** | **High**, Low, Off | Shadow quality |
| **Lighting** | Ultra, High, **Medium**, Low | Lighting quality |
| **Dynamic lights** | **On**, Off | Light from karts, sparks and headlights |
| **Bloom** | **On**, Off | Glow around bright lights |
| **Reflections** | **Full**, Half, Quarter, Off | Reflection resolution |
| **Reflection strength** | **100 %**, 50 % | Brightness of reflections |
| **Particles** | On, **Off** | Track effects such as snow and confetti. Applies from the next race |
| **Crowd** | **On**, Off | Spectators and Lakitu |
| **Distant kart AI** | High, **Medium**, Low | Update rate of distant computer karts |
| **Racers** | **12**, 10, 8, 6, 4 | Number of karts. Applies from the next race |
| **Volume** | **100 %** to Off | Game volume |
| **Show FPS** | On, **Off** | Shows the frame rate |
| **Show temperature** | On, **Off** | Shows the temperature |
| **Show battery** | On, **Off** | Shows the battery level |
| **Show clock** | On, **Off** | Shows the time |
| **Bottom screen** | GamePad, **Off** | Shows the GamePad's screen on the RG DS's bottom screen, with touch. Slightly lower performance. Requires a restart |
| **Layout** | **Standard**, Swapped | Swapped shows the game on the bottom screen. Requires a restart |
| **Controls** | | Button mapping, see below |

**Bottom screen** and **Layout** are only there with two screens. Bold is the default on the RG DS, on
Android some start higher. The R36S, and anything else with 1 GB of memory, starts with **Textures**, **Lighting** and **Distant kart AI** on Low, **Shadows**, **Dynamic lights**,
**Bloom** and **Crowd** off, and **Frame skip** on.

If a track is too slow, try **Racers** first. With my RG DS slowed down on purpose,
8 racers ran about 30 % faster than 12, and 4 racers about 60 %. **Crowd** and
**Shadows** come next.

The menu also has **Save state** and **Load state** with three slots, **Restart**
and **Quit**.

### Frame interpolation

With the **30 fps** cap, your screen shows every picture twice. With this on, the
second time is a picture made from the last two instead, so it looks smoother. It
works with 40 and 50 too, and when your handheld can't keep up with 60.

- The game itself doesn't change: same speed, and **Show FPS** still counts the
  game's own pictures.
- What you see comes up to one picture later, so steering feels a little less
  direct.
- Fast things and sharp turns can look smeared in the made pictures.
- It takes about 8 MB of memory on a 640x480 screen and some of the GPU's time. If
  a race is already slow without it, set a lower cap or leave it off.
- It only works on a 60 Hz screen.

In `play.sh` it's `INTERPOLATE=1`.

### Controls

Pick a row, press **A**, then press the button you want there or push a stick.
**B** or **FN** cancels. **Left** and **Right** go through all of them, **X** turns one
off, and the last row puts everything back.

The menu always goes by the buttons as they're printed, and so do **FN** and **Start**
together to quit. You can't lose the way back in.

## In play.sh

You don't need these to play. You can try one for a single start by adding it
after `engine/play.sh`, in the `MK8 Redux` folder:

```bash
engine/play.sh SCALE=0.4
```

To keep one, change it in `play.sh` with any text editor. An update
changes it back.

| Setting | In play.sh | What it does |
|---|---|---|
| `SCALE` | not set | The size of the picture. By itself it's your screen's own size, and never above it. `0.5` is 640 across. Lower is faster and blurrier |
| `PANEL_ROTATE` | not set | `0`, `90`, `180` or `270` turns the picture clockwise, if it comes out sideways |
| `BANANA_TOP` | not set | The screen to play on, by its name, `DSI-1` for example. `mk8rlog.txt` says which one it took |
| `KART_FAR` | `1000`, R36S `300` | How far away a computer kart has to be for **Distant kart AI**, 600 on Low whatever this says. `0` turns that off |
| `KART_LOD` | `0.08`, R36S `0.25` | When distant karts get simpler. `0` turns it off |
| `GLOW_EVERY` | `2` | Works the glow out every this many pictures. `1` is every one |
| `HIDE` | `4` | Leaves out things you can't see. `0` turns it off, try that if something flickers or disappears |
| `PAGER` | not set | The memory saver, `1` on and `0` off. By itself it's on below 2 GB of memory. It costs a little speed |
| `SOUND` | not set | `0` turns the sound off completely |
| `ALSA_DEVICE` | not set | Another sound output, if you hear nothing |

Leave the others as they are. The ones that start with `PANVK_` are for the
graphics driver, and the rest were found by a lot of test races on the RG DS.
