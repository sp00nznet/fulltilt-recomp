# Status

Updated 2026-12-23.

| | |
|---|---|
| Boots | The launcher with its three tables, and each table on its own |
| Plays | All three tables, by script: launch, ball in play, flippers, score, a whole game to the high score table |
| Around it | Table to launcher and back, pause, demo, the three resolutions, exit (code 0), high scores saved |
| Physics | 125 steps a second at any picture rate, and the same ball path to the last digit ([below](#the-physics)) |
| Sound | DirectSound opens. Music is off until Ctrl+M, as the game ships; it then streams to the MIDI device. Nobody has listened |
| Lift | 6,200 functions, 0 errors, 15 unimplemented instructions (`aad`, `sgdt`, `das`, `aaa`; not looked into, none stopped a run) |
| Build | netlab farm (clang-cl), and `Setup.cmd` end to end from a clean clone on a test VM (MSVC, 2 to 3 minutes). Both builds give the same traces |

| Launch | Flippers up | Score |
|---|---|---|
| ![](img/cadet-launch.png) | ![](img/cadet-flippers.png) | ![](img/cadet-score.png) |
| ![](img/pirates-launch.png) | ![](img/pirates-flippers.png) | ![](img/pirates-score.png) |
| ![](img/dragon-launch.png) | ![](img/dragon-flippers.png) | ![](img/dragon-score.png) |

Z lifts the left flipper only, and / the right one only:

![Z](img/flipper-left.png) ![/](img/flipper-right.png)

Paused, and the end of a scripted game:

![Paused](img/paused.png) ![High scores](img/high-scores.png)

Every image is the game's own frame (`--shot`), never a screen read.

## Not tried

- Anything by hand, or by ear: every run was scripted, on muted machines.
- The mouse nudge, the joystick, the bump keys, the key settings (F8), Help.
- Full screen, and the presenter's F9 to F12 keys.
- Play past the first turn with two to four players. (Choosing two players and
  starting a game works.)
- The intro movie's picture. The launcher plays `LOGO.AVI` on a first start
  and then shows its tables; nobody has looked at the movie.
- Skulduggery and Dragon's Keep at the two smaller resolutions.

## The physics

The original has no fixed step. Its main loop asks `timeGetTime` each pass and
moves the ball by the time since the last pass (100 ms at most), so the path
depended on how fast the PC drew. The same script at other step lengths, on
Space Cadet:

| Step | Ball at 4.8 s | Score at 20 s |
|---|---|---|
| 8 ms | 2.21, -11.84 | 27,250 |
| 16 ms | 2.02, -11.81 | 25,500 |
| 33 ms | -5.00, -10.03 | 16,250 |

Here the clock the game sees moves in steps of 8 ms, and each waits until it is
due. That is 125 a second, faster than the 1996 PCs drew, and it is our choice:
`--step` changes it. Pictures are drawn between the steps. When the PC falls
behind, they wait and the steps go on.

A 20-second script (a launch, then both flippers every second), with one trace
line per step:

| Table | Pictures a second | Steps a second | Score | Traces |
|---|---|---|---|---|
| Space Cadet | 10, 50, 58, 58 (vsync) | 124.91 to 125.00 | 27,250 | identical |
| Skulduggery | 10, 49, 58, 58 (vsync) | 124.94 to 125.00 | 307,050 | identical |
| Dragon's Keep | 10, 49, 57, 58 (vsync) | 124.94 to 125.00 | 539,500 | identical |

The runs with `--fast` (no waiting) give the same traces again. The test VM
draws in software, so 58 a second is its ceiling. Nothing above that was
measured on it.

A stop of more than 200 ms (a slow start, a MIDI device opening) is taken out
of the game's time, not caught up. The run's last line counts them.

Two keys on the same step count in the order given. That matters: Dragon's Keep
asks "Yes [Left] No [Right]".

## How it is put together

- The launcher and the three tables are four programs at the same address,
  0x400000. So they are four executables from one `host.c`. When one starts
  another (`WinExec`), the host starts the matching one of ours.
- The tables draw 8-bit pictures with `StretchDIBits`. The host keeps them as
  palette indices and pcrecomp's presenter shows them.
- Changing the resolution restarts the table through the launcher. That is the
  game's own way.
- The settings the installer wrote to the registry are made on first start, in
  `FullTilt-registry.reg`. High scores go there when the table exits.
- The game writes text to the registry with a size two letters short. Windows 95
  ignored the size. pcrecomp's private registry now does too (branch `fulltilt`).

## The disc

No CD check was met and no copy protection was found. The launcher
has an "Insert CD" message; no run brought it up, and what does was not tested.

## Running it

```
build\cadet.exe --run --headless --watchdog 60 --seconds 20 --trace a.csv ^
  --down 0x20@2 --up 0x20@3.5 --down 0x5A@6 --shot 6.1 flippers.bmp ^
  --up 0x5A@6.2 --present 16 --guest -quick -nomovie
```

Times are seconds of play since the table came up. 0x20 is Space, 0x5A is Z and
0xBF is /. `--command 0x192@7` picks a menu item (here Pause), and
`--dialogs FILE.bmp` photographs a dialog and presses its first button. Run it
again with `--present 1` and `--present 100`: `a.csv` must not change.
`--guest` and the game's own arguments go last.
