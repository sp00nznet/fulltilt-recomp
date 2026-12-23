# Changelog

## Unreleased

- 2026-12-23: first lift and boot. The launcher and three tables: 6,200
  functions, 0 lift errors, 0 unresolved imports, built at /O1 on the netlab farm.
- One host source, four programs. The launcher and the tables start each other.
- The three tables play from a script: launch, flippers, score.
- The physics has a clock of its own, 125 steps a second, whatever the
  picture rate. When a PC falls behind, pictures wait and the steps go on.
- Pausing no longer keeps a CPU core busy.
- The log can no longer hold the game up: on a slow disk a table took up to
  36 s to load, and a line printed in the main loop stalled the ball.
