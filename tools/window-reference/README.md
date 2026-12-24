# The window's reference pictures

`tests/fixtures/window-reference/<name>/` holds what v1.0.80's window looks like for a made-up state, so that v2's window
can be held to it (`app_window_prax_reference_test`, roadmap row 4.3):

- `v1.state`: the state, as v1.0.80 keeps one in a file;
- `facts.json`: the same facts as v2's window state has them, and how many frames v1.0.80 drew before the picture;
- `1x.png`, `2x.png`: v1.0.80's window, 1000x780, at 1 and 2 device pixels a logical pixel.

`record.sh` makes all of them, with v1.0.80 built from its tag: nothing there is drawn or edited by hand. Both windows are
drawn on Linux, by the same Prax commit's CPU renderer, in the same fonts (`fonts.conf`: DejaVu alone; `RECORD.txt` has
the files' hashes, which the test checks first). So the comparison is exact: the same size, and no pixel further than 8 of
255 from v1.0.80's. A picture drawn on a Mac, or by a GPU, is not comparable.

A new state: add it to `states.cpp`, record, and it is compared from then on. What of the window is not ported yet, or is
deliberately not v1.0.80's, is a named rectangle in the test, with its reason; a piece of the port takes its rectangle
away.
