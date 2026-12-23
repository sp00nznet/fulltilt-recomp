# Contributing

- Never commit game files: nothing from `game\` or `work\`, and no lifted C
  (`src/recomp/gen/`). `.gitignore` covers them; check `git status` anyway.
- No IDA or other commercial tools; pcrecomp's own pipeline only.
- Fixes that help other recomps go to pcrecomp, not here.
- No code or data from the Space Cadet decompilation.

Before a pull request:

1. `py -3 run_lift.py` reports 0 lift errors.
2. `build\cadet.exe` (dry run) prints 0 unresolved imports. So do the others.
3. If you touched the clock or the presenter, the check in
   [docs/STATUS.md](docs/STATUS.md#the-physics) still gives one trace.
