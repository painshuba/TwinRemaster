# TwinRemaster

Plays Nintendo DS games you own with a remastered picture, on two screens: 3D at the screen's own resolution with sun shadows, contact shading,
rounder models and wide screen, textures enlarged and filtered, text and sprites in their own sharp pixels (or rounded off). Made for the AYN Thor; works on other ARM64 devices with Android 11 or later.
It is built on TwinNative, installs beside it, and keeps its own games and saves.

**Status: early.** Animal Crossing: Wild World runs at full speed on an AYN Thor Max, and saves. No other commercial game has been tried.

## Get the APK

- **Windows:** install Android Studio and open it once. Then right-click `build-apk.ps1` and choose Run with PowerShell. It writes `TwinRemaster.apk` here.
- **GitHub:** put the contents of this folder in a new repository. Actions builds the app; open the Releases page on the handheld and tap `TwinRemaster.apk`.

## Use

1. Add game: a `.nds` file, or a `.twinhd` file made here. Tap it to play. The first start compiles the game.
2. Back opens the menu. *Picture* switches between remastered and the original DS picture; *Picture settings* has the detail, the textures
   (original, smooth, painted), and a switch each for rounded-off text and sprites, sun shadows, contact shading, rounder models and wide screen. They are kept for each game,
   and so is *Swap screens*: a game with its 3D on the bottom screen, such as Animal Crossing, gets wide screen when that is put on the large one.
3. Long press a game, then *Create remastered file*: one `.twinhd` with the game, the remastered textures made so far, the picture settings and
   the save. Textures are kept when the game first shows them, so play first, and create the file again later to add more.

A `.twinhd` holds the game itself: keep it to yourself. It opens only in TwinRemaster; a DS or another emulator cannot use it.

**Your own textures:** a `.twinhd` is a `.zip`. Take `textures/<name>-painted.png` (or `-smooth`), edit it, and put it back as `textures/<name>.png`, without the ending, at 1, 2, 4 or 8
times the original's size. Then add the file again. Keep `game.nds` first in the zip.

## If it is slow

*Show speed* in the menu gives two lines: the game's speed, and the remastered pictures a second. The game never waits for the picture: when the device
is too slow for it, pictures are left out. Set the detail to normal then. The second line also says whether the graphics chip or the processor draws; the processor
steps in when there is no OpenGL ES 3, without the new effects.

## Known gaps

- Wide screen shows what the game sends. A game that leaves out things beyond the DS's screen has them appear at the sides. Menus and other 2D pictures stay 4:3.
- The sun's direction is a guess for games without a profile, and their own blob shadows stay. In a game whose camera turns, the shadows turn with it.
- Any game is drawn this way, without being tuned for: its camera, its ground, a painted sky and closed rooms are told from what it sends. Where a sun would not fit, or nothing is sure, there is none. Tried in play: Animal Crossing: Wild World (which has a profile of its own), Super Mario 64 DS, Phantom Hourglass, Pokémon White, Metroid Prime Hunters, New Super Mario Bros. and Chibi-Robo: Park Patrol.
- Wide screen is for 3D. Where flat pictures reach the edges the DS's own shape stays. Games may leave out things just outside the DS's narrower view, which then come in at the sides.
- Textures are filtered, not repainted by AI. 2D art keeps its pixels, or is rounded off, not redrawn.
- Games that show 3D on both screens at once copy one of them through video memory: that one stays at the DS's resolution.
- All of TwinNative's gaps: no Wi-Fi, microphone, DSi-only games or save states; timing is approximate; copy protection is untested.

## Game profiles

`hd_profile` in `runtime/hd.c` has a line for each game tuned so far: Animal Crossing: Wild World. For any other game, lines can be added to `remaster.txt` in its `.twinhd`:
`sun=-0.6,0.4,0.7` (towards the sun: right, up, towards you) and `shadow=0.4` (how dark, 0 to 1).

## How it works

The emulated DS is not changed: it still makes its own picture, which games can read back. Beside that, `gpu3d_render.c` and `gpu2d.c` note what each frame
is made of. `runtime/hd.c` draws the large picture from the notes on a thread of its own: `hd_mesh.c` rebuilds the scene in front of the camera from the polygons as the game sent them, and rounds it;
`hd_gl.c` draws it with OpenGL ES, and enlarges and paints each texture in the frame that first shows it, so nothing has to be prepared; `hd_tex.c` finds the textures and keeps them as PNG. `hd_scene.c` follows the camera and decides about the sun. `hd_raster.c` is the processor's version.

`make test` on Linux, with clang, lld, llvm, zlib and Pillow, runs TwinNative's tests and `tests/test_hd.c`.

## Credits

Everything from TwinNative (MIT). `runtime/` and `tests/rom/` come from [dsnative](https://github.com/owenqyzhang/dsnative) (MIT, see LICENSE.dsnative) with changes.
Not affiliated with Nintendo; bring your own dumps.
