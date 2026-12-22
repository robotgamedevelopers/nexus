# The Prax window tracer, second: the GPU path (notes)

THROWAWAY, like the first (NOTES.md, which this builds on and does not repeat). The one question: can v1's view be drawn
by Prax on the GPU (Metal) straight into the IOSurface core presents, from the windowless window child, fast enough
(under 8.3 ms of work a frame at 3024x1964 at 2x and at 5120x2880 at 2x), with a frame identical in content to the CPU
one?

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
