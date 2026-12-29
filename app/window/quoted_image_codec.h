// How a quoted image is written: in the composer's checkpoint, a window's handover, and the record of what was sent.
#pragma once

#include "codec.h"
#include "transcript.h"

namespace nexus::app::window {

// A loading or failed chip is not written. A restart would read it as ready and empty.
inline std::string unsaved_chip_line(const QuotedImageRef& image) {
    const std::string name = image.path.empty() ? std::string("A file") : image.path;
    if (image.file_state == QuotedFileState::Loading) {
        return name + " was still loading, so it was not saved with the draft.";
    }
    if (image.file_error.empty()) return name + " was not saved with the draft.";
    return name + " was not saved with the draft. " + image.file_error;
}

struct SavedDraft {
    DraftState draft;
    std::vector<std::string> left_out;
};

inline SavedDraft draft_as_saved(const DraftState& in) {
    SavedDraft saved;
    saved.draft = in;
    saved.draft.quoted_images.clear();
    std::size_t seen = 0;
    auto keep = [&](const QuotedImageRef& image) {
        if (image.file_state == QuotedFileState::Ready) {
            // A file's bytes stay in the live draft. Writing them would drop the text once they no longer fit.
            if (image.file_bytes) return false;
            saved.draft.quoted_images.push_back(image);
            return true;
        }
        saved.left_out.push_back(unsaved_chip_line(image));
        return false;
    };
    for (auto& message : saved.draft.returned) {
        std::uint64_t kept = 0;
        const auto owned = message.images;
        for (std::uint64_t n = 0; n < owned && seen < in.quoted_images.size(); ++n, ++seen) {
            if (keep(in.quoted_images[seen])) ++kept;
        }
        message.images = kept;
    }
    for (; seen < in.quoted_images.size(); ++seen) (void)keep(in.quoted_images[seen]);
    std::vector<ReturnedMessage> messages;
    for (const auto& message : saved.draft.returned) {
        if (message.bytes == 0 && message.images == 0) continue;
        messages.push_back(message);
    }
    saved.draft.returned = std::move(messages);
    return saved;
}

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
