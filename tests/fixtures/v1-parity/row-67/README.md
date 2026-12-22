# v1-parity fixture, PORTS row 67: Prax keyboard and modifier-repeat commits reach v2's `main` pin

Row 67 of the PORTS list (v1.0.73, pin moved by the sync): v1 builds Prax at 77764d7c, which carries the UIKit and
Android hardware-keyboard input and the macOS modifier-repeat fix. v2's `fork` pin is 77764d7c too (the sync moved it
from fd5c91c6), but v2's `main` pin (`nexus_prax_url_main`, da2c9c6d, the fork's main) has none of the four commits.
The flip to `main` (plan N8) would lose that v1 behaviour.

The behaviour is a build input, not an MCP verb, so the fixture is the set of Prax commits whose behaviour v1 ships.

## Files

- `v1-pin.txt`: v1's pin, `git show 01058c7a:CMakeLists.txt` lines 148-149 (URL and SHA-256); comment lines 144-147
  describe the macOS fix, lines 136-138 the Java side giving the hardware keyboard.
- `required-commits.tsv`: the four commits, full SHA, the v1 PR that pinned them, and their subjects (from the fork).

## Sources (main 01058c7a; release v1.0.80, `6f6b54693`, pins the same Prax at the same lines)

- PR #844, commit 7c2ed42f2 ("android: the soft keyboard comes up, a hardware keyboard is the input, ..."): moved the
  pin fd5c91c6 -> c99549fe, bringing 84f3f94d, bcbb0269 (merged into nexus-android as 0b7660f7) and c99549fe.
- PR #996, commit 21ec30c59 ("Session menu on Command-Up/Down, ... and the Prax modifier fix"): moved the pin
  c99549fe -> 77764d7c.
- `git log fd5c91c6..77764d7c` in the fork: 84f3f94d, bcbb0269, 0b7660f7 (merge), c99549fe, 77764d7c.

## Expected on v2 (2542e007f)

`cmake/prax.cmake` line 66: `nexus_prax_url_main` = da2c9c6d9657f318bb518b155cf22482a90382c7.
`git merge-base --is-ancestor <commit> da2c9c6d` exits 1 for all four: the row is open.
## This CI job

`v1_parity_row67` is labelled `v1-parity-not-run`. The pin check reads a local Prax clone and does not fetch. This job has no Prax clone, so the check is a CMake error and can never pass here. The label is not a silent skip: the gate and the inverse both leave it out.
