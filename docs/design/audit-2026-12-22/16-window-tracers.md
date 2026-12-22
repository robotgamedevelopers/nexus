# 16. The two window tracers: what they showed (2026-12-22)

Roadmap row 4.2. Two throwaway tracers were run on the same day, after the owner's ruling that the v2 window is v1's
Prax window carried into the application layer. A tracer is declared before it starts, has a stated end, runs end to
end once, and is thrown away; what is kept is this page. Neither branch is merged and neither should be:

- `rowan/v2-window-tracer` (head `0e6c77202`): notes in `tracer/prax_window/NOTES.md`, evidence in
  `tracer/prax_window/evidence/`.
- `rowan/v2-window-tracer-gpu` (head `dfb8431ea`): notes in `tracer/prax_window/NOTES-GPU.md`, evidence in
  `tracer/prax_window/evidence-gpu/`.

The design they tested is [10-prax-window-tracer.md](10-prax-window-tracer.md).

## Where and how

A fleet Mac (M5 Pro, 18 cores, macOS 27.3, one 60 Hz display at 1x), Release with LTO, the engine running the
repository's fake vendor CLI, a scripted prompt in place of a person, and the frame written to PNG from the surface core
accepted. Nobody saw the screen, and there was no screen capture. The repository's fake CLI answers all at once, so the
pictures of a growing reply come from a copy of it changed to stream. The large sizes were forced and stretched into
the window the launcher opens; nothing ran on a real 120 Hz or 2x display.

## Tracer 1: v1's view code draws inside v2's window process

**The stated end was reached, as a proof.** In v2's own window child, v1's view code drew the tab strip with one AI
tab, v1's composer, the sending bubble in the frame of the key press, the person's entry, and then the reply in v1's
transcript look (Markdown, a table, a code block, emoji, kana and hangul), fed from v2 sync through a
`V2LinkPort : nexus::LinkPort` adapter and presented by core.

**It cannot ship as drawn.** The tracer used Prax's CPU renderer, as planned:

| Size | Work per frame, mean / p95 (ms) | Frames per second | Window child memory (MB) |
|---|---|---|---|
| 480x300 at 1x (what the launcher opens today) | 3.0 / 4.8 | 48 | 99 |
| 1920x1080 at 1x | 19.9 / 22.2 | 37 | 152 |
| 3024x1964 at 2x | 61.4 / 70.7 | 12.6 | 245 |
| 5120x2880 at 2x | 152.8 / 164.3 | 5.8 | 466 |

The budgets are 8.3 ms (120 Hz) and 16.6 ms. Nearly all of the time is the CPU render (about 10 ns a pixel, one thread,
every pixel every frame). The link poll, building v1's `Sessions` from v2's replica, layout and the commit are together
under 1 ms; the adapter itself costs 0.01 ms.

**What it settled from the design's unverified points:** the surface Mach service works from an ssh session and from a
LaunchAgent in the desktop session; a dylib built for macOS 26.0 loads into the launcher built for 13.0; v2's sources
compile inside the v1 tree as C++17 and as C++20.

**What it found:**

- The launcher's loop sleeps 16 ms with one frame in flight, so the window ran at 48 frames a second even with 3 ms
  frames, and it hard-codes the window at 960x600 over a scale of 2.
- v2 acknowledges a prompt 24 to 159 ms before the transcript holds it. The adapter has to keep the sending bubble
  until the entry is in the state, or the bubble vanishes for several frames.
- v2 pushes a growing reply about once a second, so it grows in one-second jumps.
- Of v1's window actions, one kind was sent (Send or Queue, mapped to `session.submit_prompt`) and three were answered
  locally. By reading, every other kind has no v2 command: Stop, TakeQueue, Create, Close, Load, the Set kinds,
  accounts, secrets, sign-in, ResolveLimit, terminals.
- View callbacks left unset, with nothing breaking on screen: copy, paste, drop, open link, unlock, quit, hide, restart
  client, sounds, quiet, selection, move, scale, hide mode, tab layout; terminals and the board were null.
- Input: the Mac key-code table had to be copied (Prax does not expose it); core turns Command-V into plain text, so
  v1 never sees a paste; pointer events carry no click count and scroll no phase; composition loses its selection range
  and the caret rectangle is not sent back.
- Build: the two trees cannot share an include path (`store/`, `sync/`, `codec.h` exist in both); the dylib exports
  16,514 symbols; the engine's transport, handler and manifest are in an anonymous namespace and had to be copied; Prax
  is only in the v1-legacy configure and the launcher only in v2's, so one window needs two build directories.
- Nothing that ran needed a `PrApp`. By reading, v1's window libraries use only `prAppDataWrite`, `prAppOpenUrl` and
  `prAppWake`.
- Glyphs: Latin, Greek, Cyrillic, kana, hangul and colour emoji drew correctly at 1x and 2x. Han ideographs and CJK
  punctuation drew nothing, with no width. Whether v1's own window has the same gap on macOS 27 was not checked.

## Tracer 2: the GPU frame path

**The one question:** can Prax's Metal renderer draw v1's view straight into the surface core presents, from the
windowless window child, inside 8.3 ms at laptop and 5K sizes?

**Yes, with no change to Prax.** The calls are all in Prax's public headers at the pin: `prGpuDeviceCreate` with the
Metal backend, `prGpuMetalDevice`, `prGpuMetalTextureWrap` over a texture made with
`newTextureWithDescriptor:iosurface:plane:`, `prDrawRendererCreate`; per frame `prDrawFramePrepare`,
`prDrawFrameRender`, `prGpuCommandsSubmit`, then `prGpuDeviceWait` before the commit.

| Size | GPU work per frame, mean / p95 (ms) | CPU path (ms) |
|---|---|---|
| 480x300 at 1x | 1.9 / 3.3 | 5.8 |
| 1920x1080 at 1x | 2.4 / 3.8 | 19.9 |
| 3024x1964 at 2x | 2.7 / 2.9 | 61.4 |
| 5120x2880 at 2x | 4.5 / 4.7 | 152.8 |

The two large rows are with the surface bridge's capability file made once per slot. With v2's bridge as it is, which
writes a temporary file every frame, 5K is 5.7 ms mean and 9.4 ms at p95; the excess is the file, not the GPU.

- With the launcher's 16 ms sleep set to 1 ms, frames arrived 1.7, 3.1 and 4.6 ms apart at 480x300, 3024x1964
  and 5K. The sleep is the only limit seen on the rate; one frame in flight is not.
- The GPU and CPU frames have the same content and not the same bytes: at most 1.3% of pixels differ by more than 8 of
  255, none by more than 64, all of it antialiasing on glyph and rounded-rectangle edges.
- Metal rendered into RGBA16F surfaces at the same cost, so the child side of HDR works.
- The window child stays near 100 MB resident at every size; its footprint grows by about 170 MB on the Metal path,
  measured and not explained.
- With Metal's pipeline cache empty, four frames stopped for 55 to 285 ms while a pipeline compiled on first use.
- Han ideographs are missing on the GPU exactly as on the CPU, so that gap is in fonts or shaping.

**Not covered:** one machine (a slower Apple GPU driving 5K is where the budget could still be missed); a light scene
(no overlay transparency, long transcript, pictures or terminals); resize, scale change, a second frame in flight, a
half-float frame on a screen; the other route (a remote layer handed to core) was not tried, because the direct route
met the budget.

## What core's interface and bridge need for the real thing

1. The bridge hands out its surfaces with no CPU lock and stops writing a capability file every frame.
2. A tick driven by the display in place of the 16 ms sleep.
3. The commit waits for the GPU. One frame in flight is enough for 120 Hz at these costs.
4. A way to answer a tick with "nothing changed".
5. HDR: a half-float format number, the colour space, the display's headroom sent down, and an extended-range layer
   in core. `Surface.format` has numbers only for RGBA8 and BGRA8 today, and the launcher refuses others.
6. The real window size and scale from the window.
7. Prax's pipelines made before first use.

## The layers proposed for the port (row 4.3), bottom up

This list is a proposal. A layer list is the owner's to settle, and nothing is built on it until he has.

1. One build that has both worlds (Prax and the v2 launcher), exporting three symbols.
2. The window child's runtime as a library, lifted out of `engine.cpp`.
3. The frame path: the GPU into the surface, display-driven ticks, the real window size, HDR. Depends on a new minor
   version of core's interface.
4. Input made whole in the interface (click count, scroll phase, paste as its own kind, composition).
5. Data down: the adapter is cheap; the work is what v2's server must publish (per-session harness, account, model,
   effort, names and goal; tool and bus entries; credits and usage; dashboards; a transcript sent by change and a
   growing reply pushed faster than once a second).
6. Actions up: a v2 command for each v1 action, with an "applied through N" mark.
7. The services the view asks for: clipboard, links, sounds, notifications, drag and drop, uploads.
8. What the window keeps (tab order, layout, drafts, held messages, text scale), and the same state as handover bytes.
9. Overlay behaviour.
10. Terminals, dashboards and the board.
11. Sign-in, the secret dialog and the vault channel.
12. Mobile.

Layers 1, 2, 5 and 6 do not depend on the frame path.
