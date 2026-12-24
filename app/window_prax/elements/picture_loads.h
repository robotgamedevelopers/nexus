// A picture's load off the frame thread: open, decode and upload, once for the bytes however many places draw it.
// v1.0.80's PictureLoads (src/view.h :426, src/view.cpp :11502), carried under v2's names. A reply's images
// (reply.h), a person's sent pictures and an attachment's thumbnail each draw a Picture from here.
#pragma once

#include "pr/image.h"
#include "pr/texture_cache.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace nexus::app::window_prax {

class PictureLoads {
public:
    struct Picture {
        std::shared_ptr<const std::string> bytes;
        bool done = false;                          // the load ended: `source`, or `error` why not
        const PrTextureSource* source = nullptr;
        std::string error;                          // the decoder's own name for it
        std::uint64_t id = 0;
        Picture() = default;
        Picture(const Picture&) = delete;
        Picture& operator=(const Picture&) = delete;
        ~Picture() { prTextureSourceRelease(source); }
    };
    using Handle = std::shared_ptr<Picture>;

    // Runs a load off the frame thread. Unset: a thread of its own. A test sets one that keeps the jobs.
    std::function<void(std::function<void()>)> runner;

    PictureLoads();
    ~PictureLoads();
    PictureLoads(const PictureLoads&) = delete;
    PictureLoads& operator=(const PictureLoads&) = delete;

    // The picture of `bytes`, its load started the first time they are wanted. `codecs` decodes it and `textures`, the
    // cache the window draws from, realizes it; both outlive this object (finish()). One load for one buffer: the
    // holder keeps the buffer it was given and asks with it again.
    Handle want(const std::shared_ptr<const std::string>& bytes, const PrImageCodecSet* codecs, PrTextureCache* textures);
    // The loads that ended taken in, on the frame thread. Never waits.
    void poll();
    // Whether a load has not been taken in yet: a frame is wanted, which polls.
    bool loading() const { return !loading_.empty(); }
    // Waits for the loads running: the cache they realize in is about to go.
    void finish();
    std::uint64_t started() const { return started_; }   // one per picture

private:
    struct Done {
        std::uint64_t id = 0;
        const PrTextureSource* source = nullptr;
        std::string error;
    };
    struct Inbox;
    std::shared_ptr<Inbox> inbox_;
    std::map<const std::string*, std::weak_ptr<Picture>> held_;
    std::map<std::uint64_t, std::weak_ptr<Picture>> loading_;
    std::uint64_t started_ = 0;
};

}  // namespace nexus::app::window_prax
