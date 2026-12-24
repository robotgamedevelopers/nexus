// A transport between a PrivateWindow and a PrivateServer that a test holds in its hands: each write is kept whole, in
// order, and is read only once the test has let it through. Test only.
#pragma once

#include "private_link.h"
#include "sync.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace nexus::app::signin::test {

class OneFrameLink {
public:
    struct Way {
        std::deque<std::vector<std::uint8_t>> sent;     // written, not let through
        std::vector<std::uint8_t> open;                 // let through, not read
        std::size_t at = 0;
        bool refuse = false;                            // the link takes no write now
        std::vector<std::uint8_t> all;                  // every byte ever written
    };
    class End final : public sync::ChannelTransport {
    public:
        End(Way& out, Way& in) : out_(out), in_(in) {}
        sync::Status send(const std::string& channel, const void* data, std::size_t size) override {
            if (channel != kPrivateChannel || out_.refuse) return sync::Status::make(sync::Code::Busy, "refused");
            const auto* p = static_cast<const std::uint8_t*>(data);
            out_.sent.emplace_back(p, p + size);
            out_.all.insert(out_.all.end(), p, p + size);
            return sync::Status::ok();
        }
        sync::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
            got = 0;
            if (channel != kPrivateChannel) return sync::Status::ok();
            got = std::min(capacity, in_.open.size() - in_.at);
            if (got > 0) std::memcpy(data, in_.open.data() + in_.at, got);
            in_.at += got;
            if (in_.at == in_.open.size()) {
                in_.open.clear();
                in_.at = 0;
            }
            return sync::Status::ok();
        }

    private:
        Way& out_;
        Way& in_;
    };

    Way up, down;
    End window{up, down};
    End server{down, up};

    static bool let_one(Way& way) {
        if (way.sent.empty()) return false;
        way.open.insert(way.open.end(), way.sent.front().begin(), way.sent.front().end());
        way.sent.pop_front();
        return true;
    }
    static void let_all(Way& way) {
        while (let_one(way)) {}
    }
    void cut() {
        for (Way* w : {&up, &down}) {
            w->sent.clear();
            w->open.clear();
            w->at = 0;
        }
    }
    // The type of a whole frame, from its head (private_link.cpp: four bytes of magic, then the type).
    static PrivateFrame type_of(const std::vector<std::uint8_t>& frame) { return static_cast<PrivateFrame>(frame.at(4)); }
};

}  // namespace nexus::app::signin::test
