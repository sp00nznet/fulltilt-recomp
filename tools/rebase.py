#!/usr/bin/env python3
"""Copy the four programs Full Tilt! is made of into work/rebased/, for the lift.

Each is a program of its own at 0x00400000 (the launcher starts a table with
WinExec), so each gets its own lift and its own executable. Nothing is
relocated: the step exists so the layout matches the multi-module recomps.

    py -3 tools/rebase.py            # game/ -> work/rebased/
"""
import os
import shutil

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# program -> where it is under game/. Keep in step with CMakeLists.txt.
MODULES = {'FULLTILT.EXE': '.', 'CADET.EXE': 'CADET', 'DRAGON.EXE': 'DRAGON', 'PIRATES.EXE': 'PIRATE'}


def main():
    out = os.path.join(ROOT, 'work', 'rebased')
    os.makedirs(out, exist_ok=True)
    for name, sub in MODULES.items():
        shutil.copyfile(os.path.join(ROOT, 'game', sub, name), os.path.join(out, name))
        print(name)


if __name__ == '__main__':
    main()
