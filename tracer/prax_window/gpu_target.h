// The GPU tracer's Metal side (THROWAWAY; see NOTES-GPU.md): the one thing Prax does not do for itself, a Metal texture
// made over an IOSurface the window child was handed. Plain C++ here; Metal's objects cross as untyped pointers, as
// they do in pr/gpu_metal.h.

#pragma once

#include <string>

namespace tracer {

// An id<MTLTexture> on `mtlDevice` (an id<MTLDevice>) over `ioSurface` (an IOSurfaceRef), a render target whose pixels
// are the surface's: [MTLDevice newTextureWithDescriptor:iosurface:plane:]. `halfFloat`: RGBA16Float, else BGRA8Unorm.
// Retained; release it with metalTextureRelease. Null with why on failure.
void* metalTextureOverSurface(void* mtlDevice, void* ioSurface, bool halfFloat, std::string& error);
void metalTextureRelease(void* texture);

// The device's name and whether its memory is shared with the CPU, for the log.
std::string metalDeviceSays(void* mtlDevice);

} // namespace tracer
