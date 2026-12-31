#!/bin/bash
# pngio's tests against a native .mpy on a stock Unix port: the round trips,
# then Pillow both ways. MICROPYTHON is the port and NATMOD_RUN the folder
# holding pngio.mpy; the release workflow sets both.
set -euo pipefail
cp tests/test_pngio.py "$NATMOD_RUN/"
mkdir -p "$NATMOD_RUN/out"
(cd "$NATMOD_RUN" && "$MICROPYTHON" -X heapsize=32M test_pngio.py --out out)
cp "$NATMOD_RUN/pngio.mpy" "$NATMOD_RUN/out/"
python3 tests/check_pngio_pillow.py "$MICROPYTHON" "$NATMOD_RUN/out"
