#include "picture_loads.h"

#include "pr/image_texture_source.h"
#include "pr/status.h"

#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

struct PictureLoads::Inbox {
    std::mutex lock;
    std::condition_variable idle;
    std::vector<Done> done;
    std::size_t running = 0;
};

PictureLoads::PictureLoads() : inbox_(std::make_shared<Inbox>()) {}

PictureLoads::~PictureLoads() {
    finish();
    std::lock_guard<std::mutex> hold(inbox_->lock);
    for (auto& d : inbox_->done) prTextureSourceRelease(d.source);
    inbox_->done.clear();
}

PictureLoads::Handle PictureLoads::want(const std::shared_ptr<const std::string>& bytes, const PrImageCodecSet* codecs,
                                        PrTextureCache* textures) {
    if (!bytes) return nullptr;
    if (const auto it = held_.find(bytes.get()); it != held_.end()) {
        if (auto held = it->second.lock()) return held;
        held_.erase(it);
    }
    std::erase_if(held_, [](const auto& item) { return item.second.expired(); });
    auto picture = std::make_shared<Picture>();
    picture->bytes = bytes;
    picture->id = ++started_;
    held_[bytes.get()] = picture;
    loading_[picture->id] = picture;
    // Counted from here until the job is let go, run or not (a test's runner may drop it unrun), so that finish()
    // waits for every load that may still touch the cache.
    struct Ticket {
        std::shared_ptr<Inbox> inbox;
        explicit Ticket(std::shared_ptr<Inbox> in) : inbox(std::move(in)) {
            std::lock_guard<std::mutex> hold(inbox->lock);
            ++inbox->running;
        }
        ~Ticket() {
            {
                std::lock_guard<std::mutex> hold(inbox->lock);
                --inbox->running;
            }
            inbox->idle.notify_all();
        }
    };
    // Off the frame thread: the source opened (its header read, its bytes copied) and realized in the cache, which with
    // no task pool decodes the image and puts it on the device inside this ask, on this thread. The ask is the one a
    // layout's image makes at any size (Encoded, with levels where it minifies; full detail here, so the texture serves
    // every size the picture is drawn at).
    auto job = [inbox = inbox_, ticket = std::make_shared<Ticket>(inbox_), bytes, codecs, textures, id = picture->id] {
        Done done{id, nullptr, {}};
        const PrStatus status =
            codecs != nullptr
                ? prImageTextureSourceOpenBytes({reinterpret_cast<const std::uint8_t*>(bytes->data()), bytes->size()},
                                                codecs, nullptr, PrImageTextureColor_Srgb, &done.source)
                : PrStatus_NotSupported;
        if (status != PrStatus_Ok || done.source == nullptr) {
            const auto name = prStatusName(status);
            done.error.assign(name.data, name.size);
            prTextureSourceRelease(done.source);
            done.source = nullptr;
        } else if (textures != nullptr) {
            PrTextureRegion region{};
            prTextureCacheRealize(textures, done.source, prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &region);
        }
        std::lock_guard<std::mutex> hold(inbox->lock);
        inbox->done.push_back(std::move(done));
    };
    if (runner) runner(std::move(job));
    else std::thread(std::move(job)).detach();
    return picture;
}

void PictureLoads::poll() {
    std::vector<Done> done;
    {
        std::lock_guard<std::mutex> hold(inbox_->lock);
        if (inbox_->done.empty()) return;
        done.swap(inbox_->done);
    }
    for (auto& d : done) {
        const auto it = loading_.find(d.id);
        auto picture = it != loading_.end() ? it->second.lock() : nullptr;
        if (it != loading_.end()) loading_.erase(it);
        if (!picture) {
            prTextureSourceRelease(d.source);     // nothing holds it any more
            continue;
        }
        picture->done = true;
        picture->source = d.source;
        picture->error = std::move(d.error);
    }
}

void PictureLoads::finish() {
    std::unique_lock<std::mutex> hold(inbox_->lock);
    inbox_->idle.wait(hold, [&] { return inbox_->running == 0; });
}

}  // namespace nexus::app::window_prax
