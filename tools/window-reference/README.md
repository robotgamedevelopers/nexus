# The window's reference pictures

`tests/fixtures/window-reference/<name>/` holds what v1.0.80's window looks like for a made-up state, so that v2's window
can be held to it (`app_window_prax_reference_test`, roadmap row 4.3):

- `v1.state`: the state, as v1.0.80 keeps one in a file;
- `facts.json`: the same facts as v2's window state has them, and how many frames v1.0.80 drew before the picture;
- `1x.png`, `2x.png`: v1.0.80's window, 1000x780, at 1 and 2 device pixels a logical pixel.

`record.sh` makes all of them, with v1.0.80 built from its tag: nothing there is drawn or edited by hand. Both windows are
drawn on Linux, by Prax's CPU renderer (v1.0.80 by its own commit of it, v2 by the one it has), in the same fonts (`fonts.conf`: DejaVu alone; `RECORD.txt` has
the files' hashes, which the test checks first). So the comparison is exact: the same size, and no pixel further than 8 of
255 from v1.0.80's. A picture drawn on a Mac, or by a GPU, is not comparable.

A new state: add it to `states.cpp`, record, and it is compared from then on. What of the window is not ported yet, or is
deliberately not v1.0.80's, is a named rectangle in the test, with its reason; a piece of the port takes its rectangle
away.

# Where the window stands: the referee

The referee answers one question by itself: where does v2's window differ from v1.0.80's? It gives both the same facts,
the same keys, text and clicks at the same times, and sets the pictures side by side.

| File | What it is |
|---|---|
| `scenes.txt` | the scenes: a name, the state it begins from, and what the person does |
| `scene_states.cpp` | those states; every name in them is made up |
| `tests/fixtures/window-scenes/<scene>/{1,2}x.png` | v1.0.80's own window at the end of each scene, at two scales |
| `shot.cpp`, `scenes.sh` | what drives v1.0.80 and records them |
| `app/tests/window_referee.cpp` | what drives v2's real window engine over the real sync, and compares |
| `tests/fixtures/window-scenes/states/` | the states as `scene_states.cpp` wrote them: v1.0.80 reads the `.state`, v2 the same facts as `.json` |
| **`not-yet.txt`** | **what is not v1.0.80's: the scenes, the place, whose it is and why** |

## Run it

On Linux with clang (a Mac or a GPU draws other pixels), CMake, Ninja, Rust and the package `fonts-dejavu-core`:

    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
        -DNEXUS_PRAX_WINDOW=ON
    cmake --build build --target app_window_referee
    ctest --test-dir build -R '^app_window_referee_' -LE nightly -j 8       # one test a scene, at 1x: right, or not?

For the whole table, which is where the window stands today:

    tools/window-reference/referee.sh "$(find build -name app_window_referee -type f)" . tests/fixtures/window-scenes out

It takes about a minute on ten cores, and leaves v2's pictures in `out/<scene>/`. The tests draw at 1x; the 2x pictures,
which take most of the time, are one test, `app_window_referee_at_2x`, run each night. If every scene fails, look first at
`app_window_prax_reference_fonts` and `app_window_referee_record`: with other font files every letter is another picture.

## Read what it says

A line a scene and scale: the name, the scale, the pixels that differ at all, those further than 8 of 255, the furthest,
and then the places that differ, largest first, as `left,top,right,bottom(pixels)` in logical px of the 1000 by 780
window. `the same` is the same to the last pixel. The last line counts them.

**A scene that passes is not always the same.** It passes when no pixel is further than 1 of 255 from v1.0.80's (what
another processor may round otherwise) outside the places `not-yet.txt` names for it. So that file is the list of work
left, and the table's `the same` is what is finished. Where a place is the whole window the table says `nothing is held`:
that scene's pass says nothing at all until its line is gone. A line of it:

    find-open find-match | 10,55,410,95 | W2: the find field's focus ring has one line, not the kit's two

is: in these two scenes, in this place, for this reason, and W2 is the piece of the port it belongs to (F the foundation,
G rules, keys and words, W1 the transcript, W2 scrolling, selection and find, W3 the prompt, W4 the lights, W5 sounds, W6 menus and
pickers, W7 cards, lock and help, W8 the header, W9 dashboards, W10 terminals, P2 input, S settings; D1 to D5 the facts
the server gives the window: transcript, AIs and sessions, actions, terminals, secrets and sign-in).
"On purpose" and "the rig" are not work.

Each failure is a line that begins with `FAIL`:

- `is not v1.0.80's: ... pixels ... differ, at <places>`: something changed that nobody named. Mend it, or name it with its
  reason. A place that is so at one scale alone is named `2x:left,top,right,bottom`.
- `is v1.0.80's by now, so take it from not-yet.txt`: a piece is finished. Take the line away; from then on it is held.
- anything else (`was not drawn by Prax`, `a step could not be done`, `the window did not open`, a line of `not-yet.txt`
  that cannot be read): the scene could not be judged. That says nothing of the window until it is mended.

To see a place, v1.0.80 on the left:

    tools/window-reference/crop.py tests/fixtures/window-scenes/help/1x.png out/help/1x.png 230,10,300,60 seen.png 6

## What it does not see

Only what `scenes.txt` has is compared: no terminal, no page of archived sessions, no image menu, no picture in a reply,
no sign-in's card, no readiness of an AI, no sound, nothing of the overlay, nothing of how long anything takes, and
**nothing of what the window sends**: a command that cleared the prompt and went nowhere looks right.

Facts that `put_facts` in the referee cannot give v2 yet leave a card undrawn, and `not-yet.txt` says so in those words.
v1.0.80's window here has no page view, so of a dashboard only the header is compared.

Both windows are set up alike, and each of these once made a false difference: the servers go silent after the start, and
v1.0.80's numbers what it is asked; hide mode starts off; the first tab is selected; v2's own "Dashboard" tab is closed in
every scene but `strip-as-opened`; the lock is made one that can lock.

## Record again, or add a scene

v1.0.80 does not change, so its pictures are drawn again only for a new scene, or for other fonts. v2 may have a newer
Prax than v1.0.80: it is judged by what it draws. On Linux with clang, the packages of v1.0.80's window (its
`docs/setup.md`) and Go:

    git worktree add ../v1 v1.0.80
    tools/window-reference/record.sh ../v1 ../v1-build tests/fixtures/window-reference   # builds v1.0.80; the still ones
    tools/window-reference/scenes.sh ../v1-build tests/fixtures/window-scenes            # the scenes: all, or name some
    git status --short tests/fixtures                                                    # nothing: the same byte for byte

A new scene is a line in `scenes.txt`, with its state in `scene_states.cpp` if none there serves; the steps are listed at
the head of `shot.cpp`. A new kind of step goes into both drivers. `scenes.sh` refuses a scene that looks
like another one in v1.0.80: it would show nothing of its own. Recorded twice, the pictures are the same byte for
byte, and a scene with no steps is what v1.0.80's own `--screenshot` gives: that is how the recorder is known to be right.
