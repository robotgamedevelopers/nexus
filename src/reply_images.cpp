#include "reply_images.h"

#include <algorithm>

namespace nexus {

const ImageSlot& ReplyImages::want(const ImageRef& ref, std::uint64_t frame) {
    auto [it, made] = slots_.try_emplace(ref);
    if (made) order_.push_back(ref);
    it->second.drawn = frame;
    return it->second;
}

std::vector<ImageRef> ReplyImages::issue() {
    std::vector<ImageRef> out;
    std::size_t flying = inFlight();
    for (auto at = order_.begin(); at != order_.end();) {
        if (fault != Fault::NoCap && flying >= kMaxInFlight) break;
        auto slot = slots_.find(*at);
        if (slot == slots_.end() || slot->second.state != ImageState::Wanted) {
            at = order_.erase(at);
            continue;
        }
        slot->second.state = ImageState::Fetching;
        out.push_back(*at);
        ++flying;
        at = order_.erase(at);
    }
    return out;
}

void ReplyImages::answer(const ImageRef& ref, ImageAnswer how, std::string bytesOrWhy) {
    auto it = slots_.find(ref);
    if (it == slots_.end() || it->second.state != ImageState::Fetching) return;
    auto& slot = it->second;
    switch (how) {
    case ImageAnswer::Bytes: {
        std::string why;
        ImageFacts facts;
        if (fault == Fault::NoRecheck || checkImage(bytesOrWhy, &facts, &why)) {
            slot.state = ImageState::Shown;
            slot.facts = facts;
            slot.bytes = std::make_shared<const std::string>(std::move(bytesOrWhy));
        } else {
            slot.state = ImageState::Refused;
            slot.why = "what came is no image: " + why;
        }
        break;
    }
    case ImageAnswer::Refused:
        slot.state = ImageState::Refused;
        slot.why = bytesOrWhy.empty() ? std::string("the server refused it and gave no reason") : std::move(bytesOrWhy);
        break;
    case ImageAnswer::Unreached:
        if (fault == Fault::EndlessRetry || ++slot.tries < kMaxTries) {
            slot.state = ImageState::Wanted;
            order_.push_back(ref);
        } else {
            slot.state = ImageState::Refused;
            slot.why = "the server could not be reached for it (" + std::to_string(kMaxTries) + " tries)" +
                (bytesOrWhy.empty() ? std::string() : ": " + bytesOrWhy);
        }
        break;
    }
}

std::vector<ImageRef> ReplyImages::trim(std::uint64_t frame) {
    std::vector<ImageRef> gone;
    std::size_t held = heldBytes();
    if (held > kMaxHeldBytes) {
        std::vector<std::map<ImageRef, ImageSlot>::iterator> shown;
        for (auto it = slots_.begin(); it != slots_.end(); ++it)
            if (it->second.state == ImageState::Shown && it->second.drawn != frame) shown.push_back(it);
        std::sort(shown.begin(), shown.end(), [](auto a, auto b) { return a->second.drawn < b->second.drawn; });
        for (auto it : shown) {
            if (held <= kMaxHeldBytes) break;
            held -= it->second.bytes->size();
            gone.push_back(it->first);
            slots_.erase(it);
        }
    }
    if (slots_.size() > kMaxSlots) {
        std::vector<std::map<ImageRef, ImageSlot>::iterator> refused;
        for (auto it = slots_.begin(); it != slots_.end(); ++it)
            if (it->second.state == ImageState::Refused && it->second.drawn != frame) refused.push_back(it);
        std::sort(refused.begin(), refused.end(), [](auto a, auto b) { return a->second.drawn < b->second.drawn; });
        for (auto it : refused) {
            if (slots_.size() <= kMaxSlots) break;
            gone.push_back(it->first);
            slots_.erase(it);
        }
    }
    return gone;
}

const ImageSlot* ReplyImages::find(const ImageRef& ref) const {
    const auto it = slots_.find(ref);
    return it == slots_.end() ? nullptr : &it->second;
}

std::size_t ReplyImages::inFlight() const {
    return static_cast<std::size_t>(std::count_if(slots_.begin(), slots_.end(),
        [](const auto& s) { return s.second.state == ImageState::Fetching; }));
}

std::size_t ReplyImages::heldBytes() const {
    std::size_t n = 0;
    for (const auto& [ref, slot] : slots_)
        if (slot.state == ImageState::Shown && slot.bytes) n += slot.bytes->size();
    return n;
}

} // namespace nexus
