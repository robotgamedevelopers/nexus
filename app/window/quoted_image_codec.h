// How a quoted image is written: in the composer's checkpoint, a window's handover, and the record of what was sent.
#pragma once

#include "app/store/codec.h"
#include "transcript.h"

namespace nexus::app::window {

inline void write_quoted_image(store::Writer& w, const QuotedImageRef& image) {
    w.str(image.path);
    w.str(image.blob_id);
    w.str(image.alt);
    w.u8(static_cast<std::uint8_t>(image.header.format));
    w.u32(image.header.width_px);
    w.u32(image.header.height_px);
    w.bytes(store::ByteSpan(image.original_bytes));
}

// False for a format this build does not know: the image is read, its format Unknown. The reader says if it ran out.
inline bool read_quoted_image(store::Reader& r, QuotedImageRef& image) {
    image.path = r.str();
    image.blob_id = r.str();
    image.alt = r.str();
    const std::uint8_t format = r.u8();
    const bool known = format <= static_cast<std::uint8_t>(ImageFormat::Webp);
    image.header.format = known ? static_cast<ImageFormat>(format) : ImageFormat::Unknown;
    image.header.width_px = r.u32();
    image.header.height_px = r.u32();
    image.original_bytes = r.bytes();
    return known;
}

}  // namespace nexus::app::window
