# The Prax window tracer, second: the GPU path (notes)

THROWAWAY, like the first (NOTES.md, which this builds on and does not repeat). The one question: can v1's view be drawn
by Prax on the GPU (Metal) straight into the IOSurface core presents, from the windowless window child, fast enough
(under 8.3 ms of work a frame at 3024x1964 at 2x and at 5120x2880 at 2x), with a frame identical in content to the CPU
one?

**Answer: yes.** With no change to Prax, the window child draws v1's view with Prax's Metal renderer straight into
core's IOSurface slot and commits after the GPU has finished. On the bench Mac (M5 Pro) a frame's work, tick received
to surface committed, is 2.7 ms at 3024x1964 (p95 2.9) and 4.5 ms at 5120x2880 (p95 4.7), against 61 ms and 153 ms on
the CPU. The frames hold the same content as the CPU's and are not the same byte for byte: at the two large sizes
under 0.4% of pixels differ by more than 8 of 255 (at most 1.3% in the small real window), none by more than 64, all
on the edges of glyphs and rounded corners. Two things outside the render were found on the way: v2's bridge makes a
temporary file for every frame, which gives the commit a tail of 4 to 94 ms (those numbers are with the file made once
a slot; with v2's way the 5K frame is 5.7 ms mean and 9.4 ms at p95); and the launcher's 16 ms sleep is the only thing
that holds the rate at 45 to 48 frames a second (with it at 1 ms the same frames came 218 to 580 a second).

The log below was written as the work went; the numbers, the calls, the findings and what the port needs follow it.

## Log

### 2026-12-22, set-up

- Branch `rowan/v2-window-tracer-gpu` from `rowan/v2-window-tracer` at `0e6c77202`. The code stays in
  `tracer/prax_window/` beside the first tracer's, in the same module, so that one build draws both ways and the two
  frames of one moment can be compared in one process: `NEXUS_TRACER_GPU=1` chooses the GPU path.
- Read Prax at the pin (77764d7c) before writing anything. **The hint that Prax's Metal backend might only render to
  its own window's drawable is wrong: it needs no patch.** What is already there, in public headers:
  - `prGpuDeviceCreate(PrGpuBackend_Metal, &options)` (`pr/gpu_select.h`) or `prGpuMetalCreate` (`pr/gpu_metal.h`):
    a Metal device with no window, no `PrApp` and no swap chain. With no task pool in the options the creation runs
    during the call.
  - `prGpuMetalDevice(device)`: the device's `id<MTLDevice>`.
  - `prGpuMetalTextureWrap(device, id<MTLTexture>, usage, &texture)`: the application's Metal texture as a texture of
    the device, retained until the texture is released.
  - `prDrawRendererCreate(PrDrawRendererBackend_Default, device, ...)`: the GPU renderer (the fragment renderer) on it;
    `prDrawFrameCreate`, `prDrawFramePrepare(frame, list, &target)`, `prDrawFrameRender(frame, pass, origin)` draw a
    draw list into any pass, as `lib/studio/app/src/studio_window.cpp`'s `render()` draws into a swap chain's drawable.
  - `prGpuCommandsSubmit` returns a fence, `prGpuDeviceWait(device, fence)` waits until the command buffer's completed
    handler has run, and `prGpuCommandsOnDone` gives Metal's own GPU seconds for it.
- So the only Metal call the tracer makes itself is `[MTLDevice newTextureWithDescriptor:iosurface:plane:]`
  (`gpu_target.mm`), on Prax's device.
- What v2 does not give: `app/application/surface_bridge_mac.mm`'s bridge hides its IOSurfaces (it hands out a locked
  base address), and its class is in an anonymous namespace. The tracer carries a copy that hands the IOSurfaceRef out
  and can acquire a slot with no CPU lock (`gpu_bridge.mm`). v2's own file is not edited.

### 2026-12-22, the first GPU frame (headless, from an ssh session)

- It built at the first attempt (11 steps on top of the first tracer's build) and drew at the first run:
  `NEXUS_TRACER_GPU=1 Nexus --headless --once --state-dir <empty> --window-dylib <tracer dylib>` from ssh printed
  `Nexus.app interactive startup ok: bidirectional local sync and child IOSurface 960x600` and exited 0. Core's
  `--once` check reads the presented surface back and found it the right size and not blank: so core saw the pixels
  the GPU wrote, through the unchanged NXIO capability.
- Metal works in the windowless child started from ssh: device 'Apple M5 Pro', unified memory. Making the device, the
  texture cache and the fragment renderer took 33 ms at start-up.
- The first frame cost 114 ms: 98 ms in the first pass's encode (Prax compiling its pipelines on first use), 8 ms in
  prepare, 3.5 ms waiting for the GPU. Later frames are measured below.
- `evidence-gpu/ssh-once/`: the GPU frame, the CPU frame of the same draw list, and their difference. 1.0% of pixels
  differ at all, 0.44% by more than 8 of 255, none by more than 32: glyph edges.

### 2026-12-22, in the desktop session, four sizes

- `run/run.sh NAME stream WxH@S NEXUS_TRACER_GPU=1` as the first tracer ran it (a LaunchAgent of its own in `gui/<uid>`).
  The scripted scene reached its end at the real window size (480x300 at 1x) and at 1920x1080 at 1x, 3024x1964 at 2x
  and 5120x2880 at 2x, at the first attempt each. Core took every frame (no "invalid IOSurface frame", no "stopped
  producing frames" in any run's stderr).
- My own mistake, not a finding: the first loop over the sizes ran in zsh, which does not split `$r`, so three runs
  had names with spaces in them and no size. Removed and run again by name.
- The very first GUI run had frames of 114, 50 and 222 ms among 1.4 ms ones. Each was in the pass's encode: Prax makes a
  Metal pipeline the first time something needs it, in the frame. Later runs had none: Metal keeps compiled pipelines
  in the per-user cache of the app's bundle identifier. Measured on purpose at the end (`gpu-cold-real`,
  `gpu-warm-real`).
- The 5K run's p95 was over 8.3 ms and the cause was not the GPU: the commit. Its parts were timed
  (`V2Side::commitParts`): all of the tail is in writing the capability, v2's `mkstemp`, `pwrite`, `unlink` for every
  frame. Went around it in the tracer's own bridge: the file is made once a slot and each frame sends a duplicate of
  its descriptor (`NEXUS_TRACER_CAP=slot`). The commit became 0.05 ms flat.
- `run.sh` ended three runs in a row with "exited after 0s" while the app was in fact starting: straight after
  `launchctl bootstrap` the agent can be "spawn scheduled", and the script took anything but "running" as gone. It now
  waits 3 s before it believes that. (The first tracer's script had the same race and was lucky.)
- The launcher's loop: `NEXUS_TRACER_LOOP_SLEEP_US=1000` in place of its 16 ms sleep, the one change, measured once at
  three sizes.
- Half-float slots (`NEXUS_TRACER_HALF=1`): Metal made a texture over an RGBA16F IOSurface and Prax rendered into it
  (target format `PrPixelFormat_RgbaF16`) at the same cost. Core took the frames, labelled BGRA8 because its interface
  has no other number, and nobody saw what its layer made of them.
- The CPU path of this same build at 3024x1964 (`cpu-stream-mbp14`): 62 ms render, 63.6 ms a frame. The first tracer's
  numbers hold.

## How: the exact calls

At start, in the window child, before the handshake (`prax_window.cpp` `makeGpu`; 20 to 33 ms in all):

1. `prGpuDeviceCreate(PrGpuBackend_Metal, &options)` with default options (no task pool, so it is ready on return).
   No window, no `PrApp`, no swap chain, no run loop. It works from an ssh session and from a LaunchAgent.
2. `prTextureCacheCreate` on that device, `prSvgGlyphDecoderCreate` on the cache (emoji), as `lib/studio` does.
3. `prDrawRendererCreate(PrDrawRendererBackend_Default, device, &options, &renderer)`: the fragment renderer.
4. `prDrawFrameCreate(renderer)`: one frame object.

Once for each slot of the bridge, and again when the size changes (`targetFor`; 0.1 ms each):

5. `[MTLDevice newTextureWithDescriptor:iosurface:plane:]` on `prGpuMetalDevice(device)`, BGRA8Unorm (or
   RGBA16Float), usage render target and shader read, storage shared (`gpu_target.mm`). The only Metal call the tracer
   makes.
6. `prGpuMetalTextureWrap(device, texture, RenderTarget | Sampled, &wrapped)`; the tracer releases its own reference.

Each frame, after v1's rounds and `praxLayoutCompositorPlay` into a draw list, exactly as the first tracer:

7. `prGpuCommandsBegin(device, nullptr, &commands)`.
8. `prDrawFramePrepare(frame, list, &target)` with the pixel extent, `PrPixelFormat_Bgra8` and the commands.
9. `prGpuCommandsTextureBarrier(commands, wrapped, all, Discard, ColorAttachment)`,
   `prGpuPassBegin` on `prGpuPassDescColor(wrapped, PrGpuLoad_Clear, transparent)`,
   `prDrawFrameRender(frame, pass, {0, 0})`, `prGpuPassEnd`, a barrier back to `FragmentRead`.
10. `prGpuCommandsOnDone` (for Metal's GPU seconds), `fence = prGpuCommandsSubmit(commands)`.
11. `prGpuDeviceWait(device, fence)`: returns once the command buffer's completed handler has run. Only then:
12. the bridge's commit: the NXIO capability to core, unchanged, and the heartbeat.

This is `lib/studio/app/src/studio_window.cpp`'s `render()` with the swap chain's drawable replaced by the wrapped
texture and the present replaced by the wait and the commit.

## What ran, and where the evidence is

Machine and builds as the first tracer: mini-m5, Apple M5 Pro, macOS 27.3, one display 1920x1080 at 1x and 60 Hz;
Release, Prax's LTO on. The window is 480x300 px there (the launcher's 960x600 over 2); the larger sizes are drawn at
that size whatever the tick says (`NEXUS_TRACER_SIZE`) and core stretches the surface into its window, as before.
Every folder under `evidence-gpu/` has the run's `tracer.log` (one line a frame with every phase, then SUMMARY lines;
gzipped for the fast runs), `processes.txt` (`ps`, resident KB third), `launch.txt` and the run's stderr without the
launcher's own Objective-C class warnings.

| folder | what |
|---|---|
| `ssh-once` | headless `--once` from ssh: the first GPU frame, the CPU frame of the same draw list, their difference |
| `gpu-stream-real`, `-1080`, `-mbp14`, `-5k` | the scripted scene on the GPU at 480x300 at 1x, 1920x1080 at 1x, 3024x1964 at 2x, 5120x2880 at 2x: all ten PNGs and the log. The bridge as v2's (a capability file a frame), the launcher's loop as it is |
| `gpu-stream-mbp14-capslot`, `gpu-stream-5k-capslot` | the same with the capability file made once a slot (logs) |
| `gpu-fast-real`, `-mbp14`, `-5k` | the launcher's sleep at 1 ms, the capability once a slot, no PNGs (logs) |
| `gpu-fast-5k-capframe` | the same at 5K with v2's capability file a frame (log) |
| `gpu-compare-real`, `-1080`, `-mbp14`, `-5k` | the GPU run with every PNG moment also rendered on the CPU and compared (COMPARE lines), and for `07-reply-complete` the GPU frame, the CPU frame (`.cpu.png`) and the difference (`.diff.png`: white where equal, black at a difference of 32 or more) |
| `gpu-cold-real`, `gpu-warm-real` | a run with Metal's pipeline cache deleted first, and the next run |
| `gpu-half-mbp14` | half-float RGBA slots at 3024x1964: log and two PNGs |
| `cpu-stream-mbp14` | this build's CPU path at 3024x1964 (log) |
| `build-logs` | the configure and build logs |

The pictures are the IOSurface slot's bytes, mapped read-only after the GPU finished and before the commit, at the same
moments and under the same names as the first tracer's.

## The numbers

Per frame, in the window child, milliseconds, every frame after the first. "work" is tick received to surface
committed, less the tracer's own PNG writing. prepare is `prDrawFramePrepare`; encode is the pass, the render call and
the submit; "GPU wait" is the wall time from the submit to the completed handler, and "GPU time" is Metal's own
GPUEndTime less GPUStartTime, which lies inside the wait. The CPU columns are the first tracer's.

The scene on the GPU with the bridge as v2 has it and the launcher as it is:

| size | work mean / p50 / p95 | layout | prepare | encode | GPU wait | (GPU time) | commit mean / p95 / max | frames/s | CPU: work mean | CPU: frames/s |
|---|---|---|---|---|---|---|---|---|---|---|
| 480x300 at 1x (the real window) | 1.9 / 1.5 / 3.3 | 0.29 | 0.14 | 0.06 | 0.78 | 0.11 | 0.56 / 0.51 / 16.3 | 47.7 | 5.8 (3.0 with the fixture) | 45 |
| 1920x1080 at 1x | 2.4 / 2.1 / 3.8 | 0.29 | 0.28 | 0.06 | 1.17 | 0.48 | 0.53 / 0.43 / 14.3 | 44 | 19.9 | 37 |
| 3024x1964 at 2x | 3.2 / 2.8 / 4.3 | 0.31 | 0.25 | 0.06 | 1.96 | 1.25 | 0.59 / 0.71 / 15.6 | 45.5 | 61.4 | 12.6 |
| 5120x2880 at 2x | 5.7 / 4.6 / 9.4 | 0.33 | 0.29 | 0.06 | 3.70 | 3.03 | 1.24 / 4.42 / 94.5 | 45 | 152.8 | 5.8 |

Frames a second here are 1000 over the median tick-to-tick interval (20.9 to 22.7 ms): the mean interval at the large
sizes holds the tracer's own PNG writing, over a second for a 5K picture. Every size sits at the launcher's ceiling.

With the capability file made once a slot (the launcher as it is, PNGs written):

| size | work mean / p50 / p95 / max | commit mean / max |
|---|---|---|
| 3024x1964 at 2x | 2.69 / 2.58 / 2.88 / 37.5 | 0.06 / 0.21 |
| 5120x2880 at 2x | 4.51 / 4.43 / 4.66 / 37.9 | 0.05 / 0.20 |

(The one 37 ms frame in each is v1's known fallback-font layout hitch on the first emoji, as in the first tracer.)

With the launcher's sleep at 1 ms as well (no PNGs):

| size | work mean / p50 / p95 | layout | prepare | GPU wait | (GPU time) | interval mean | frames/s | while the reply grew |
|---|---|---|---|---|---|---|---|---|
| 480x300 at 1x | 0.58 / 0.53 / 0.86 | 0.09 | 0.07 | 0.34 | 0.11 | 1.72 | 581 | 610 |
| 3024x1964 at 2x | 2.19 / 2.25 / 2.54 | 0.13 | 0.20 | 1.76 | 1.26 | 3.05 | 328 | 323 |
| 5120x2880 at 2x | 3.84 / 3.93 / 4.53 | 0.15 | 0.22 | 3.35 | 2.77 | 4.59 | 218 | 228 |
| 5120x2880 at 2x, a capability file a frame | 3.92 / 4.12 / 4.87 | 0.15 | 0.21 | 3.20 | 2.64 | 4.78 | 209 | 223 |

Against the budgets:

- **8.3 ms (120 Hz): met at every size**, the two asked about included: 2.7 ms at 3024x1964 and 4.5 ms at 5120x2880,
  p95 2.9 and 4.7. With v2's capability file a frame the 5K frame is still 5.7 ms mean and 4.6 median, but its p95 is
  9.4: the file, not the GPU.
- **The GPU's own time is the cost that grows with the pixels**: 0.11, 0.48, 1.25 and 3.0 ms, about 0.2 ns a pixel at
  the large sizes on this GPU, against the CPU renderer's 10 ns. The wait costs 0.7 ms more than the GPU's own time at every size (the
  submit, the scheduling and the completed handler waking the thread).
- Everything on the CPU side is small and does not grow with the pixels: layout 0.3 ms, prepare 0.14 to 0.33 ms, encode
  0.06 ms, commit 0.05 ms once the file is gone. The scene is light for the GPU renderer: two passes (the target's and
  one 16-pixel layer), 13 to 23 draw calls, 50 to 770 primitives a frame, 5 to 550 KB uploaded.
- A frame that follows 16 ms of idleness costs more than one that follows another at once: at the real size 1.5 ms
  against 0.53, the layout 0.19 against 0.08 and the wait 0.78 against 0.29. The parts are the same; the machine is
  slower to wake.
- **The launcher's 16 ms sleep is the limit on the frame rate, and the only one seen**: with it at 1 ms, frames came
  1.7, 3.1 and 4.6 ms apart, one frame in flight as before. One frame in flight is not what limits the rate at these
  costs.

Other measurements, GPU against the first tracer's CPU:

| | 480x300 | 1080 | 3024x1964 at 2x | 5K at 2x |
|---|---|---|---|---|
| Command-Enter to the sending bubble drawn (the next frame) | 3.7 ms (CPU 4.3 to 4.7) | 2.9 (19.5) | 3.5 (60.7) | 5.3 (155) |
| a sync change applied to the frame showing it committed, mean | 3.2 ms (CPU 4.5 to 9.0) | 5.0 (23.4) | 6.0 (71.1) | 7.2 to 13.8 (170) |
| window child, resident (`ps`), no PNGs written | 99 MB (CPU 99 to 102) | not run | 101 MB (245) | 100 MB (466) |
| window child, footprint (`phys_footprint`) | 168 to 240 MB (CPU 61) | 213 to 253 | 292 to 317 | 414 to 474 |

- Memory: the child's resident size no longer grows with the surface, because nothing in the child maps the
  IOSurfaces (with PNGs written, which map them and copy them, `ps` showed 104, 143, 219 and 359 MB). Its footprint,
  which counts the IOSurfaces and Metal's memory, is higher than the CPU path's by about 170 MB at the real size: the
  Metal device, its pipelines and the renderer's own textures. The three slots are 2, 25, 71 and 177 MB of it at the
  four sizes. Not taken apart further. The footprint moved between 170 and 240 MB within runs at the real size.
- Over 3,190 frames of the fast run the resident size rose from 91.0 to 98.9 MB, about 2.5 KB a frame. The tracer's
  own per-frame records are a tenth of that. Not chased. Prax's Metal backend wraps its own calls in autorelease
  pools, so the child's lack of a run loop is not it.
- Time to first frame, real window: launch to the first frame committed 294 and 325 ms in two runs with Metal's cache
  warm (CPU 332 to 335), 511 ms cold. (A third warm run took 886 ms: its first tick came 685 ms after the child
  started, and core sends that only once the server child is ready.) Making the device and renderer is 20 to 33 ms of
  the child's start. The first frame's work is 13 to 16 ms in most warm runs (49 at most) and 116 ms cold.
- The 5 s deadline never tripped.

### Pipelines made on first use

With Metal's pipeline cache for the app's bundle identifier deleted (`gpu-cold-real`), four frames stopped for a
pipeline: the first frame (92 ms), the second (101 ms, the first with a tab), the sending bubble's first frame (55 ms),
and one in the growing reply (285 ms). Each is in the encode: `prGpuPipelineCreateGraphics`, called by the fragment
renderer when a draw first needs that pipeline. The next run (`gpu-warm-real`) had none (worst encode 0.43 ms). So a
person's first launch after an install, an update of the app or of macOS, has these stops, and v1's own window has
them today for the same reason: it is Prax's renderer, not the embedding. A change of the target's format makes new
pipelines too (the half-float run had one 223 ms frame).

## The pixel comparison

At each PNG moment of a `gpu-compare-*` run the same draw list was also rendered by the first tracer's CPU renderer
(on a memory device of its own, with a glyph decoder of its own) into a buffer, and the two BGRA8 frames compared. A
pixel's difference is its largest channel difference, of 255. At `07-reply-complete` (the whole reply: Markdown,
table, code, emoji, kana, hangul, accents):

| size | pixels differing at all | by more than 8 | by more than 32 | worst | mean difference |
|---|---|---|---|---|---|
| 480x300 | 3,583 (2.49%) | 403 (0.28%) | 0 | 23 | 0.090 |
| 1920x1080 | 34,163 (1.65%) | 12,939 (0.62%) | 1 | 33 | 0.136 |
| 3024x1964 | 54,368 (0.92%) | 22,159 (0.37%) | 3 | 45 | 0.082 |
| 5120x2880 | 94,090 (0.64%) | 34,268 (0.23%) | 3 | 49 | 0.052 |

Over all 41 comparisons (ten moments at four sizes, and the headless first frame): no pixel differs by more than 64;
at most three pixels of a frame differ by more than 32; the worst single difference is 49; the share differing by more
than 8 is 0.003% to 0.63% at the three large sizes and 0.25% to 1.28% at 480x300, where text is a larger part of the
frame. What differs, from the difference pictures: the edges of
glyphs, where the two renderers' antialiasing gives different coverage (some glyphs of a line differ along their
whole outline and their neighbours not at all, so it goes with a glyph's sub-pixel position), and, much fainter, the
edges of rounded rectangles and the emoji (pictures scaled by different filters). The worst pixels are on Greek
letters in the "accents and symbols" line. Nothing is missing, moved or of another colour: flat areas are equal to the
last bit. The frames are the same in content and not the same byte for byte.

Han ideographs are absent from the GPU frames exactly as from the CPU ones ("日本語" in the prompt, "中文文本" in the
reply). So that gap is not in the CPU renderer: it is before the draw list, in fonts or shaping.

## What changed

- **Prax: nothing.** No patch file is in this folder because none was needed. Everything used is in public headers at
  the pin (77764d7c): `pr/gpu_select.h`, `pr/gpu_metal.h`, `pr/draw_renderer.h`, `pr/draw_select.h`.
- **v2 proper: ten lines**, on top of the first tracer's `--window-dylib` and CMake option: in
  `app/engine/macos_client_main.mm`, `NEXUS_TRACER_LOOP_SLEEP_US` replaces the live loop's 16 ms sleep when set,
  marked TRACER ONLY, not for main. Unset, the loop is as it was.
- **The tracer** (all in `tracer/prax_window/`):
  - `gpu_target.h`, `gpu_target.mm`: the Metal texture over an IOSurface.
  - `gpu_bridge.h`, `gpu_bridge.mm`: v2's `MacSurfaceBridge` copied, handing out the slot's IOSurfaceRef, acquiring
    with no CPU lock for the GPU, a read-only lock for the PNGs, the row length chosen by `IOSurfaceAlignProperty`,
    any number of slots, half-float slots, and the capability file once a slot. `v2_side.cpp` uses it for both paths;
    v2's own `surface_bridge_mac.mm` is no longer compiled into the tracer and is not edited.
  - `v2_side.h`: the slot carries its IOSurface and a generation; `acquireGpu`, `lockRead`, `unlockRead`,
    `commitParts`.
  - `prax_window.cpp`: the GPU path beside the CPU one, the per-slot wrapped textures, the new phases, the comparison,
    the half-float PNG, memory now and then.
  - `run/run.sh`: a label of its own and the start race fixed. `run/build.sh`: the reservation's name.

## For the port: what core's interface and v2's bridge need

1. **The bridge hands out its IOSurfaces** and does not lock them for the CPU when the GPU draws. Rows as the system
   aligns them. The child makes one Metal texture a slot and keeps it until the size changes.
2. **The capability without a file a frame.** A slot's capability never changes; make its file once a slot, or put
   the token in the surface message itself. Today's file a frame costs 0.25 to 0.5 ms and stalls for 4 to 94 ms now
   and then, and a child that dies between `mkstemp` and `unlink` leaves the file (two such, a day old, were in the
   bench's `/tmp`, not this tracer's).
3. **A tick driven by the display**, not a 16 ms sleep: a display link in core for the window's screen, the tick
   carrying the time the frame will be shown. Nothing else limits the rate.
4. **The commit waits for the GPU** (a fence, as here), so core never shows a half-drawn surface. It costs the child
   0.8 to 3.7 ms of standing still a frame. One frame in flight is enough for 120 Hz at these costs. More than one in
   flight would let the next frame's layout start during that wait; it needs the commit sent from the completed
   handler (the runtime's sends made safe from a second thread), frame numbers that may complete out of step with
   ticks, and enough slots that the child never draws into one the window server may still be showing (three slots
   and one in flight leave two frames of distance; the GPU writes the surface in place, so drawing into a shown slot
   would tear).
5. **A way to say "nothing changed"** to a tick, so that an idle window draws nothing (v1's `windowWantsFrame`).
6. **Formats for HDR.** `Surface.format` has numbers for RGBA8 and BGRA8 only and the launcher refuses any other. HDR
   needs a number for half-float RGBA, the colour space said with it (Prax renders encoded extended sRGB), the
   display's headroom going down to the child, and core's layer set for extended range. The child's side works
   already: Metal renders into RGBA16F IOSurface slots at the same cost.
7. **The real window's size and scale** from the window, not 960x600 over 2, and a size change arriving with the
   tick: the bridge then makes new slots and the child new textures (0.1 ms each; not exercised).
8. **Pipelines before they are needed**, or the first-use stops above stay: a warm-up at start, or Prax making its
   pipelines ahead of use (a request to Prax's author; v1's window wants it as much).

## The remote layer, by reading only

Not tried: the direct route met the budget. What it would need: Prax's Metal swap chain takes only an `NSView`
(`gpu_shared_metal.mm` puts a `CAMetalLayer` on it; there is no surface kind for a bare layer), so the child would
make a view with no window, or Prax would gain a layer surface kind; the layer exported through `CAContext` and hosted
in core by `CALayerHost`, both private; core's interface carrying a context id in place of surfaces; and core's
"last surface" and rescue view rethought, since core would no longer hold the pixels. It would give presentation
timed by the window server and HDR without new formats. It stays the fallback it was.

## What was not done

- Nobody looked at the screen (no screen capture, by instruction). The pictures are the IOSurface's bytes; that core
  showed them is known from its taking every frame and, headless, from its own read-back.
- One machine, an M5 Pro. The GPU's time goes with the pixels (3.0 ms for 14.7 million here); a slower Apple GPU at a
  5K screen was not measured and is the place the budget could still be missed.
- The display is 60 Hz at 1x: the large sizes were forced and stretched, and nothing was shown at 120 Hz.
- The scene is the first tracer's: one tab, a short transcript, an opaque window. Not drawn: the overlay with its
  transparency and backdrop, a long transcript, pictures, terminals, dashboards.
- No resize, no change of scale, no second frame in flight, no commit without the wait (to see the tearing it
  prevents), no half-float frame seen on a screen.
- The slow rise in memory over thousands of frames and the 170 MB of footprint the Metal path adds were measured
  and not explained.
- Han ideographs still do not draw.

## The bench Mac afterwards

- No sudo was used and nothing was installed. Every build held one slot of the CI pool
  (`nova-reserve run --why rowan-window-tracer-gpu --dir /var/lib/nova-ci-builds`), niced; the build used no compile
  cache. The app ran from ssh once (headless) and otherwise as a LaunchAgent of the tracer's own label, removed after
  each run. No process was left.
- Deleted at the end: the working folder (`rowan-working/nexus-v2-window-tracer-gpu`, 1.9 GB); the Metal pipeline
  cache the runs made (`com.apple.metal` inside the per-user cache folder `com.mas-bandwidth.nexus.v2`, which is older
  and was left); and the five `rust-objcopy` crash reports the from-scratch build caused, each of which names this
  tracer's folder (the same fault the first tracer's notes describe). The first tracer's 27 reports are still there.
