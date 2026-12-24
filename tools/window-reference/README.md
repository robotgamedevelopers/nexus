# The window's reference pictures

`tests/fixtures/window-reference/<name>/` holds what v1.0.80's window looks like for a made-up state, so that v2's window
can be held to it (`app_window_prax_reference_test`, roadmap row 4.3):

- `v1.state`: the state, as v1.0.80 keeps one in a file;
- `facts.json`: what v2's window state has of them so far (the tabs, for the header), and how many frames v1.0.80 drew
  before the picture. A piece that ports another part adds its section there, by `states.cpp`;
- `1x.png`, `2x.png`: v1.0.80's window, 1000x780, at 1 and 2 device pixels a logical pixel.

`record.sh` makes all of them, with v1.0.80 built from its tag: nothing there is drawn or edited by hand. Both windows are
drawn on Linux, by the same Prax commit's CPU renderer, in the same fonts (`fonts.conf`: DejaVu alone). `RECORD.txt` has
Prax's commit and the hashes of the fonts and of every file here, which are checked first. So the comparison is close to
exact: the same size, no pixel further than 8 of 255 from v1.0.80's, and at most one in a thousand that differs at all.
When it was recorded, none did. A picture drawn on a Mac, or by a GPU, is not comparable.

A new state: add it to `states.cpp`, record, and it is compared from then on. What of the window is not ported yet, or is
deliberately not v1.0.80's, is a named rectangle in the test, with its reason. Once what is in it is v1.0.80's, the test
fails until the rectangle is taken away, so none outlives its reason.

## The driven scenes: the referee

`scenes.txt` names what a person can do to the window, from a state of `scene_states.cpp`: keys, text, clicks, a lock, a file
dropped in. `shot.cpp` drives v1.0.80's own window through each (its real FrameHost over a server that answers nothing), and
`scenes.sh` keeps the pictures under `tests/fixtures/window-scenes/`. `app/tests/window_referee.cpp` drives v2's real
window engine through the same steps, at the same times, over the real sync, and sets the pictures side by side:
`app_window_referee_<scene>`, one test a scene. Driven with no steps, v1.0.80 gives its own `--screenshot`, byte for byte.

What is not v1.0.80's yet is a place in `not-yet.txt`, with the piece that owns it. To see where a scene stands:

    app_window_referee <repository> <repository>/tests/fixtures/window-scenes/states <repository>/tests/fixtures/window-scenes <out> <scene>

and `referee.sh` runs them all. A new scene: a line in `scenes.txt` (and its state), record with `scenes.sh` in v1.0.80's
build, and add the pictures.
