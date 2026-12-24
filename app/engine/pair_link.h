// The link between core's two children, the server and its own window: how it ends, and how it is made again, with
// neither child exiting (core restarts both when either exits, core/supervisor/supervisor.cpp). A client may only lose
// its own connection: whatever the window sends that the server cannot take ends this link, and the server, its AIs and
// every other window go on. The same holds the other way round.
//
// The link runs on core's ordered relay between the two (app.pair.sync.*), which carries whatever is said. So each end
// has to know which bytes are of the link before and which of the new one:
//
//   window                          server
//        <------------- close       it could not take something: its sync is gone, and what still comes is dropped
//        open ------------->        the window has let go of the old link too: all it sent before this was of it
//        <------------- open        after a rest: a new sync is there. The window says hello
//
// The window ends it by saying close and open at once. A close that crosses another changes nothing: the window says
// open once for each link that ended, and the server answers an open only while it has no link.
//
// The rest is the server's: at first a quarter of a second, doubled up to four seconds while links end soon after they
// were made. A window that breaks its link as fast as it can is given no more of the server's loop than that.
//
// No I/O here and no time of its own. models/PairLink.tla is the model, bound by pair_link_walk.cpp.
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>

namespace nexus::app::engine {

inline constexpr std::int64_t kPairRestFirstMs = 250;
inline constexpr std::int64_t kPairRestMostMs = 4000;
// A link that lasted this long was a good one: the next rest is the first again.
inline constexpr std::int64_t kPairProvedMs = 10'000;

class PairServerEnd {
public:
    bool up() const noexcept { return up_; }        // what the window sends is taken, and it is sent to
    // The first link is there from the start: the window's hello is the first thing it says.
    void started(std::int64_t now) noexcept {
        up_ = true;
        made_at_ = now;
    }
    // The link ends here. True: the window is to be told (close).
    bool end(std::int64_t now) noexcept {
        if (!up_) return false;
        up_ = false;
        asked_ = false;
        rest_ = now - made_at_ >= kPairProvedMs || rest_ == 0 ? kPairRestFirstMs : std::min(rest_ * 2, kPairRestMostMs);
        rest_until_ = now + rest_;
        return true;
    }
    // The window let go of the link it had, and wants another. True: that link was still up here and ends now, so the
    // window is to be told (close); one that keeps to the above says close first.
    bool open_heard(std::int64_t now) noexcept {
        const bool ended = end(now);
        asked_ = true;
        return ended;
    }
    // Time to make the new one: then started(), and the window is told (open).
    bool due(std::int64_t now) const noexcept { return !up_ && asked_ && now >= rest_until_; }

private:
    bool up_ = false, asked_ = false;
    std::int64_t made_at_ = 0, rest_ = 0, rest_until_ = 0;
};

class PairWindowEnd {
public:
    bool up() const noexcept { return up_; }        // what the server sends is taken, and it is sent to
    // The window cannot go on with the link. True: the server is to be told, close and then open.
    bool end() noexcept { return std::exchange(up_, false); }
    // The server ended it. True: it is to be told open.
    bool close_heard() noexcept { return std::exchange(up_, false); }
    // The server has a new link. True: hello is due.
    bool open_heard() noexcept {
        if (up_) return false;
        up_ = true;
        return true;
    }

private:
    bool up_ = true;
};

}  // namespace nexus::app::engine
