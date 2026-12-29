// How a quoted image is written: in the composer's checkpoint, a window's handover, and the record of what was sent.
#pragma once

#include "codec.h"
#include "composer.h"
#include "transcript.h"

#include <memory>
#include <utility>

namespace nexus::app::window {

// Takes out of a draft that is about to be written what is not written: an image that is loading or failed, which would be
// read back as ready and empty, and, unless `with_files`, the pasted and dropped files. v1.0.80 writes no attachment and
// says nothing of it (src/tab_order.h Composer): what the person typed is what is kept.
inline void leave_out_files(DraftState& draft, bool with_files) {
    (void)composer::take_images(draft, [&](const QuotedImageRef& image) {
        return !ready_image(image) || (image.file_bytes && !with_files);
    });
}

inline void write_quoted_image(store::Writer& w, const QuotedImageRef& image) {
    w.str(image.path);
    w.str(image.blob_id);
    w.str(image.alt);
    w.u8(static_cast<std::uint8_t>(image.header.format));
    w.u32(image.header.width_px);
    w.u32(image.header.height_px);
    w.bytes(store::ByteSpan(quoted_bytes(image)));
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

// What the window before had above its prompt is a file here too: shared, not copied with every edit, and not written to the
// disk, but for a long paste, which is the person's words.
inline void take_as_file(QuotedImageRef& image) {
    if (!image.blob_id.empty() || image.path == kPastedName) return;
    image.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::exchange(image.original_bytes, {}));
}

// A draft's messages that came back.
inline void write_returned(store::Writer& w, const DraftState& draft) {
    w.u32(static_cast<std::uint32_t>(draft.returned.size()));
    for (const auto& message : draft.returned) {
        w.u64(message.order);
        w.u64(message.bytes);
        w.u64(message.images);
    }
}

// False for lengths that the held text, read before it, does not have.
inline bool read_returned(store::Reader& r, DraftState& draft) {
    const auto count = r.u32();
    std::uint64_t bytes = 0;
    for (std::uint32_t i = 0; i < count && r.ok(); ++i) {
        ReturnedMessage message;
        message.order = r.u64();
        message.bytes = r.u64();
        message.images = r.u64();
        if (message.bytes > draft.held_text.size() - bytes || message.images > 0xffffffffu) return false;
        bytes += message.bytes;
        draft.returned.push_back(message);
    }
    return r.ok();
}

}  // namespace nexus::app::window
