# Status

Updated 2026-12-23. Checked again on 2026-12-25 from a clean clone with the
pcrecomp `main` of that day (c5ef977) and the disc's image mounted as a drive: `Setup.cmd` took 2.5
minutes, the three 20-second traces [below](#the-physics) came out the same to the byte, each table
played three or four games by itself to the high scores, and the launcher started Space Cadet.

| | |
|---|---|
| Boots | The launcher with its three tables, and each table on its own |
| Plays | All three tables, by script and by a player of our own that presses only the keys: missions, quests and modes, multiball, tilt, two to four players, game over, names for the high scores ([below](#played-further)) |
| Around it | Table to launcher and back, pause, demo, the three resolutions, exit (code 0), high scores there after a restart |
| Window | The presenter's: scaling, full screen, F10 with the game's own menus in it, dialogs on top of the full screen |
| Controls | Keys, the F8 dialog's changes, mouse nudge, Xbox controller with an analogue plunger ([below](#controls-and-latency)) |
| Physics | 125 steps a second at any picture rate, and the same ball path to the last digit ([below](#the-physics)) |
| Sound | DirectSound opens. Music is off until Ctrl+M, as the game ships; it then streams to the MIDI device. Nobody has listened |
| Lift | 6,200 functions, 0 errors, 15 unimplemented instructions (`aad`, `sgdt`, `das`, `aaa`; not looked into, none stopped a run) |
| Build | clang-cl on our build farm, and `Setup.cmd` end to end from a clean clone on a test VM (MSVC, 2 to 3 minutes). Both builds give the same traces |

| Space Cadet | Skulduggery | Dragon's Keep |
|---|---|---|
| ![](img/cadet-score.png) | ![](img/pirates-flippers.png) | ![](img/dragon-flippers.png) |

Z lifts the left flipper only, and / the right one only. The end of a scripted
game:

![High scores](img/high-scores.png)

Every image is the game's own frame (`--shot`), never a screen read.

## Not tried

- Anything by hand, or by ear: every run was scripted, on muted machines.
- A real controller (a stand-in `xinput1_4.dll` was, below), and the game's own
  joystick option.
- A real GPU, or a display above 60 Hz: the test VM draws in software.
- Help. The disc's help is a Windows 95 `.hlp`, which Windows no longer opens.
- The intro movie's picture. The launcher plays `LOGO.AVI` on a first start
  and then shows its tables; nobody has looked at the movie.
- Skulduggery and Dragon's Keep at the two smaller resolutions.

## Played further

`--auto SEED` plays by itself: it watches the ball and presses the flippers,
the plunger and now and then a bump, all as keys. It is not good at it, and it
starts a new game after each. `--events` logs what the table says.
With `--fast`, 20 minutes of play take about two.

| | Seen |
|---|---|
| Space Cadet | Launch Training, Target Practice and Science missions accepted; Science completed (jackpot 1,250,000, replay awarded); wormholes, weapons, flags and engine upgraded; game over |
| Dragon's Keep | Quests: Rescue Maiden, Dragon Pass, Dragon Hoard, Wizard's Fury, Fire Lizards selected, and quest bonuses. Gargoyle Gaggle-Ball with two balls in play. Game over |
| Skulduggery | Lava-Ball with three balls in play. Modes: Tavern, Treasure Hunt, Storm, Attack Ship, Bermuda Triangle. Bonuses, game over |

| Mission completed | Gaggle-Ball | Lava-Ball |
|---|---|---|
| ![](img/cadet-mission.png) | ![](img/dragon-multiball.png) | ![](img/pirates-lavaball.png) |

The same seed gives the same game: five of these games, run again on another
machine, logged the same 2,266 events.

Holding a bump key says "Careful...", then "TILT!" after a quarter of a second,
on all three tables; the flippers are dead until the ball is lost.

![](img/dragon-tilt.png)

Two players on Space Cadet, four on Dragon's Keep and three on Skulduggery each
played whole games, turn by turn, and each player who made the table was
asked for a name. After Game > Exit and a new start the scores were there, on all
three. Like the original, the game writes them when it exits: end the
process another way and they are lost.

Sounds and Music switch from the menu and by keys, say so on the table, and are
still set after a restart.

## Controls and latency

F8 changes a key (the left flipper to D: D lifts it, Z no longer does, and the
controller follows). Its "Use Mouse for Nudging (In Full Screen Mode)" worked
only in the original's own full screen; it works in ours. A dialog opened in
full screen comes up on top of it with the pointer shown.

A controller's bump is a tap of 100 ms however long the stick is held: the game
counts the time, and a held bump is a tilt. The analogue plunger sets the
number the Space key counts up.

From a key (or trigger) to the flipper, ms: the mean of 150 presses in three
alternating runs (least to most):

| | Flipper moves | Picture handed to the display |
|---|---|---|
| `--classic`: the keys as the game reads them | 8.9 (0.2 to 29.0) | 25.2 (14.6 to 54.0) |
| Now | 4.2 (0.3 to 11.8) | 16.1 (2.4 to 44.7) |
| Now, a trigger (a stand-in controller) | 5.7 (0.6 to 21.2) | 17.6 (3.1 to 41.9) |

A key that arrives while the loop waits for the next step goes into that step,
not the one after. Pictures are made just before the display wants them.
Measured on a VM without a GPU at about 60 pictures a second; what the display adds is
not in it.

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

### Smooth motion

A picture shows the ball and the flippers between their last two steps, at the
moment the picture is for: up to 8 ms behind. They are moved there, drawn by the game's own
routines, and moved back. The steps never see it: with it on, with it off (`--classic`) and at
`--vsync 0 --present 4`, the script above gives identical traces and scores on
all three tables.

The same 20 seconds of Space Cadet at 60 pictures a second, by where each
picture drew the moving ball on its path:

| | Pictures between two steps | Spread of the moment shown (5% to 95%) |
|---|---|---|
| Smooth motion | 836 of 860 | 0.01 ms |
| Off | 2 of 860 | 7.9 ms |
| `--classic` | 1 of 857 | 7.8 ms |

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
  ignored the size. pcrecomp's private registry now does too
  (pcrecomp#308).

## The picture

The disc has each table drawn at exactly three sizes, for windows of 600x416,
752x520 and 960x666. The largest table pictures in the data files are 583x751
(Space Cadet), 503x679 (Dragon's Keep) and 569x683 (Skulduggery), 8-bit. The
largest is what the game picks here and what is shown. Nothing sharper exists,
so the rest is scaling (F12).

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

Tests of the controller need no controller: build the target `xinput1_4`, put the DLL
beside the programs and use `--pad BUTTONS,LT,RT,LX,LY,RX,RY@S`. `--latency 50` and
`--latency-pad 50` measure the table above; `--pictures FILE.csv` logs where each
picture drew the ball. `PRESENT_SHOT=FILE.bmp` saves the window as it was drawn.
