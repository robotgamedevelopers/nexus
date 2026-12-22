// The GPU tracer's Metal side (THROWAWAY; see gpu_target.h and NOTES-GPU.md). No ARC: retains and releases are written.

#include "gpu_target.h"

#import <Metal/Metal.h>
#include <IOSurface/IOSurface.h>

namespace tracer {

void* metalTextureOverSurface(void* mtlDevice, void* ioSurface, bool halfFloat, std::string& error) {
    @autoreleasepool {
        id<MTLDevice> device = static_cast<id<MTLDevice>>(mtlDevice);
        IOSurfaceRef surface = static_cast<IOSurfaceRef>(ioSurface);
        if (device == nil || surface == nullptr) {
            error = "metal: no device or no IOSurface";
            return nullptr;
        }
        MTLTextureDescriptor* desc = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:(halfFloat ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm)
                                         width:IOSurfaceGetWidth(surface)
                                        height:IOSurfaceGetHeight(surface)
                                     mipmapped:NO];
        // What the swap chain's drawables are: a render target that shaders may also read (a backdrop reads beneath).
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> texture = [device newTextureWithDescriptor:desc iosurface:surface plane:0];
        if (texture == nil) {
            error = "metal: newTextureWithDescriptor:iosurface:plane: returned nil";
            return nullptr;
        }
        texture.label = @"nexus tracer: core's IOSurface slot";
        return texture;     // +1 from new
    }
}

void metalTextureRelease(void* texture) {
    [static_cast<id<MTLTexture>>(texture) release];
}

std::string metalDeviceSays(void* mtlDevice) {
    @autoreleasepool {
        id<MTLDevice> device = static_cast<id<MTLDevice>>(mtlDevice);
        if (device == nil) return "no device";
        std::string out = device.name != nil ? device.name.UTF8String : "?";
        out += device.hasUnifiedMemory ? ", unified memory" : ", separate memory";
        out += device.isHeadless ? ", headless" : ", has a display";
        out += device.isLowPower ? ", low power" : "";
        return out;
    }
}

} // namespace tracer
