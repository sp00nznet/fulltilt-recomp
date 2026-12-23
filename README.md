# Full Tilt! Pinball — Static Recompilation

Static recompilation of **Full Tilt! Pinball** for Windows 95 (Maxis and
Cinematronics, 1996) from its shipping programs to C, on
[pcrecomp](https://github.com/sp00nznet/pcrecomp)'s `native32` runtime. All
three tables are here: Space Cadet, Skulduggery and Dragon's Keep. The game's
own code runs the ball, the lights, the missions and the score. No emulator,
and the binaries are not patched.

![Space Cadet](docs/img/cadet-score.png)

## Status

**All three tables play**, by script: the plunger launches, the flippers answer
their keys and the score climbs. The launcher starts each table and the tables
go back to it. Nobody has played it by hand yet, and nobody has listened to it.
See **[docs/STATUS.md](docs/STATUS.md)** for what was measured and what was not
tried.

| Program | Functions | What it is |
|---|---|---|
| `FULLTILT.EXE` | 383 | the launcher |
| `CADET.EXE` | 1,822 | Space Cadet |
| `PIRATES.EXE` | 2,068 | Skulduggery |
| `DRAGON.EXE` | 1,927 | Dragon's Keep |

0 lift errors, 0 unresolved imports.

![Skulduggery](docs/img/pirates-flippers.png) ![Dragon's Keep](docs/img/dragon-flippers.png)

## Getting started

You need **your own Full Tilt! Pinball disc**: the CD, a mounted ISO, or a
folder with its files. This repository contains no game files and no generated
source.

1. Download this repository and unzip it somewhere with 1 GB free.
2. Double-click **`Setup.cmd`**. It checks the tools (Python, Visual Studio
   2022 C++) and asks before it installs any, finds the disc or asks for it,
   copies its `WIN95\FULLTILT` folder to `game\`, lifts, builds, and makes a
   shortcut.
3. Double-click `Full Tilt` in that folder.

By hand:

```
robocopy E:\WIN95\FULLTILT game /E
py -3 tools\rebase.py        # game\ -> work\rebased\
py -3 tools\catalog.py       # finds the functions
py -3 run_lift.py            # src\recomp\gen\, 0 errors expected
build.cmd                    # build\fulltilt.exe and the three tables
build\fulltilt.exe --run     # or cadet.exe, pirates.exe, dragon.exe
```

This needs an up-to-date pcrecomp `main` (23 December 2026 or later); Setup
checks, and says so if yours is older.

## Playing

| Key | |
|---|---|
| Z and / | left and right flipper (the left and right mouse buttons too) |
| Space | hold and let go: the plunger |
| X, . and Up | bump the table |
| F2, F3, F8 | new game, pause, change the keys |
| Ctrl+M | music (off at first; F3 to go on playing) |
| F4 or F11 | full screen |
| F10 | the picture's settings |

Settings and high scores are in `FullTilt-registry.reg`, in the folder it is
started from. The Windows registry is not touched. `PCRECOMP_MUTE=1` in the
environment silences it.

For testing, `--headless` runs on a desktop of its own, `--shot S FILE.bmp`
saves the game's own frame, `--down`, `--up` and `--command` script input, and
`--trace FILE.csv` logs the ball at every step
([docs/STATUS.md](docs/STATUS.md#running-it)). `--help` lists the rest.

## License

This repository's own code is MIT ([LICENSE](LICENSE)). Full Tilt! Pinball is
© 1995-1996 Maxis and Cinematronics. None of its files, and nothing generated
from them, is in this repository ([NOTICE.md](NOTICE.md)).
