// The window's record of the images AI replies name by path (`![what](/abs/path.png)`, docs/policy.md "Images in
// replies"). The window runs on any machine, so it reads no disk of its own: it asks the server for each image
// (`nexus-server reply-image`, through link/client_port.h requestImage), and the server reads it only from where that
// session's AI reads (server/reply_image.h). Each image is one slot here, keyed by its session and path:
//
//   wanted    the view drew its place and nothing is asked yet
//   fetching  asked; at most kMaxInFlight at once
//   shown     its bytes came, and are an image by their own bytes (image_check.h, checked again here)
//   refused   the server refused it, the bytes were no image, or the server could not be reached kMaxTries times:
//             the place shows the reason, never nothing
//
// A shown image the view has not drawn for a while is let go past kMaxHeldBytes and asked again when it is drawn again.
// No OS, no time (the caller counts its frames), no Prax: models/ReplyImages.tla is its model, and
// tests/model/reply_images_walk.cpp binds the two.

#pragma once

#include "image_check.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nexus {

struct ImageRef {
    std::uint64_t session = 0;
    std::string path;
    auto operator<=>(const ImageRef&) const = default;
};

enum class ImageState { Wanted, Fetching, Shown, Refused };

struct ImageSlot {
    ImageState state = ImageState::Wanted;
    std::string why;                                // refused: the reason the place shows
    std::shared_ptr<const std::string> bytes;       // shown: the image's bytes
    ImageFacts facts;                               // shown: its kind and extent
    std::uint64_t drawn = 0;                        // the frame the view last drew it in
    unsigned tries = 0;                             // the asks that could not reach the server
};

// How an ask ended: the image's bytes, the server's refusal and its reason, or the server not reached.
enum class ImageAnswer { Bytes, Refused, Unreached };

class ReplyImages {
public:
    static constexpr std::size_t kMaxInFlight = 2;
    static constexpr unsigned kMaxTries = 3;
    static constexpr std::size_t kMaxHeldBytes = 64 * 1024 * 1024;
    static constexpr std::size_t kMaxSlots = 256;
    // The most images one message shows; the rest show a line that says so.
    static constexpr std::size_t kMaxPerMessage = 8;

    // The image's slot as the view draws it in `frame`: a new one is wanted.
    const ImageSlot& want(const ImageRef& ref, std::uint64_t frame);
    // The asks to make now, each slot wanted to fetching, in the order they were wanted, at most kMaxInFlight in all.
    std::vector<ImageRef> issue();
    // An ask's end. Only a fetching slot takes it. Bytes are checked again (checkImage); a refusal keeps its reason;
    // an unreached server wants the image again, until kMaxTries, then refuses with the reason.
    void answer(const ImageRef& ref, ImageAnswer how, std::string bytesOrWhy);
    // Lets go of shown images not drawn in `frame`, the least recently drawn first, until what is held is within
    // kMaxHeldBytes, and of the oldest refusals past kMaxSlots. Returns the refs let go.
    std::vector<ImageRef> trim(std::uint64_t frame);

    const ImageSlot* find(const ImageRef& ref) const;
    const std::map<ImageRef, ImageSlot>& slots() const { return slots_; }
    std::size_t inFlight() const;
    std::size_t heldBytes() const;

    // The model's broken variants, for the reversed witnesses of the trace (tests/model/reply_images_walk.cpp).
    enum class Fault { None, NoRecheck, NoCap, EndlessRetry };
    Fault fault = Fault::None;

private:
    std::map<ImageRef, ImageSlot> slots_;
    std::vector<ImageRef> order_;   // the wanted, oldest first
};

} // namespace nexus
