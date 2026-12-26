# Changelog

## [0.1.0] - 2026-12-25

- 2026-12-23: first lift and boot. The launcher and three tables: 6,200
  functions, 0 lift errors, 0 unresolved imports, built at /O1.
- One host source, four programs. The launcher and the tables start each other.
- The three tables play from a script: launch, flippers, score.
- The physics has a clock of its own, 125 steps a second, whatever the
  picture rate. When a PC falls behind, pictures wait and the steps go on.
- Pausing no longer keeps a CPU core busy.
- The log can no longer hold the game up: on a slow disk a table took up to
  36 s to load, and a line printed in the main loop stalled the ball.
- The remaster round: smooth motion, an Xbox controller with an analogue
  plunger, quicker flippers, mouse nudging in our full screen, the game's menus
  in F10, and `--classic` for the game as it was.
- `--auto` plays a table by itself; missions, quests, modes, multiball, tilt and
  games for two to four players have now been seen.
- The launcher's files, and the installer workflow.
- What F9, F11, F12 and the menu change in `--classic` is no longer saved over your own settings.
