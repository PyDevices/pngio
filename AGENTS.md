# AGENTS.md

- Tests need a MicroPython with pngio in it, built from v1.29.0 with `USER_C_MODULES=<this folder>` ([README](README.md#build-it-into-firmware)). Run `tests/test_pngio.py --out DIR`, then `python3 tests/check_pngio_pillow.py <micropython> DIR` (needs numpy and Pillow).
- `tests/test_pngio.py` needs `-X heapsize=32M`.
- A folder named `pngio` in the current directory imports as an empty package, so run tests from somewhere that has none.
- `src/mod_pngio.c` is both the firmware binding and the native module's: keep the module tables that only firmware uses under `#if !MICROPY_ENABLE_DYNRUNTIME`, and see the [kit's traps](https://github.com/PyDevices/micropython-natmod) before adding statics.
- The native build needs `MPY_DIR`, pyelftools and `ar`; `NATMOD_KIT_REF` in `natmod/Makefile` pins the kit.
- On a board, a frozen `pngio` wins over `/lib` on MicroPython and CircuitPython.
- When you publish a `pngio-vX.Y.Z` release, untick **Set as latest**.
- Examples follow one style. Start a file under `examples/` with the three REUSE licence lines, then a docstring: a one-line imperative summary, a short paragraph on what it shows, then `Needs:`, `Run it:` and `Tested on:` in that order, naming only where it ran. Put settings under `# Change these to match your setup.` and a full-sentence comment above each step. Leave out issue numbers, bench port names and session history. A style-only rewrite never changes behaviour.
