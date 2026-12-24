// The window's record of reply images (app/window/transcript.h ReplyImageCache) driven through a seeded walk of draws,
// asks, answers and trims, each step recorded for AppReplyImagesTrace.tla, which checks it against AppReplyImages.tla:
// v1.0.80's tests/model/reply_images_walk.cpp over v2's cache. The server is a fake that answers each ask as the model's
// environment may: an image only for those it may send, and for any a refusal, a lost link, or bytes that are no image.
// No time (the walk counts frames), no sockets, no files but its own output.
//
//   app_window_reply_images_walk SEED STEPS OUT.tla [--faulty-keepsunseen]
//
// --faulty-keepsunseen records an image a trim let go of as still shown (what a cache that never let go would do): the
// trace check must refuse it.
#include "transcript.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::window;

constexpr int kRefs = 12;       // the images the walk draws: 1..kRefs
constexpr int kAllowed = 10;    // the server may send 1..kAllowed

std::string key(int i) { return "/w/" + std::to_string(i) + ".png"; }

const char* state(const ReplyImageCache& images, int i) {
    const auto* slot = images.find(key(i));
    if (slot == nullptr) return "none";
    switch (slot->state) {
    case ReplyImageState::Wanted: return "wanted";
    case ReplyImageState::Fetching: return "fetching";
    case ReplyImageState::Shown: return "shown";
    case ReplyImageState::Refused: return "refused";
    }
    return "none";
}

// A PNG by its header, 64 by 64, `size` bytes long.
std::vector<std::uint8_t> image(std::size_t size) {
    std::vector<std::uint8_t> out{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13,
                                  'I',  'H', 'D', 'R', 0,    0,    0,    64,   0, 0, 0, 64};
    out.resize(size);
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_window_reply_images_walk SEED STEPS OUT.tla [--faulty-keepsunseen]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    bool faulty = false, fired = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-keepsunseen") != 0) return 2;
        faulty = true;
    }
    std::ofstream out(argv[3], std::ios::binary);
    ReplyImageCache images;
    const auto pick = [&](int low, int high) { return low + static_cast<int>(rng() % static_cast<unsigned>(high - low + 1)); };
    // Images of 9.5 MiB, so that eight shown pass the 64 MiB held and a trim lets some go.
    const auto big = image(10u * 1024u * 1024u - 512u * 1024u);

    out << "---- MODULE AppReplyImagesTraceData ----\nRefCount == " << kRefs << "\nAllowedCount == " << kAllowed
        << "\nTraceTries == " << ReplyImageCache::kMaxTries << "\nTraceInFlight == " << ReplyImageCache::kMaxInFlight
        << "\nTrace == <<\n";
    bool first = true;
    int records = 0;
    const auto record = [&](const std::string& op, int ref, const std::string& kind, const std::vector<int>& refs,
                            int shown_still = 0) {
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", ref |-> " << ref << ", kind |-> \"" << kind
            << "\", refs |-> {";
        for (std::size_t i = 0; i < refs.size(); ++i) out << (i != 0 ? ", " : "") << refs[i];
        out << "}, slot |-> <<";
        for (int i = 1; i <= kRefs; ++i) {
            out << (i > 1 ? ", " : "") << '"' << (i == shown_still ? "shown" : state(images, i)) << '"';
        }
        out << ">>, tries |-> <<";
        for (int i = 1; i <= kRefs; ++i) {
            const auto* slot = images.find(key(i));
            out << (i > 1 ? ", " : "") << (slot != nullptr ? slot->tries : 0u);
        }
        out << ">>]";
        first = false;
        ++records;
    };
    record("init", 0, "", {});
    std::uint64_t frame = 1;
    // A faulty walk goes on until its fault has fired, within a bound.
    for (int step = 0; records < steps + 1 || (faulty && !fired && step < 100000); ++step) {
        ++frame;
        const int what = pick(0, 9);
        if (what < 4) {
            const int ref = pick(1, kRefs);
            (void)images.want(key(ref), key(ref), key(ref), "", frame);
            record("want", ref, "", {});
        } else if (what < 6) {
            std::vector<int> asked;
            const auto issued = images.issue_fetches();
            for (int i = 1; i <= kRefs; ++i) {
                for (const auto& k : issued) {
                    if (k == key(i)) asked.push_back(i);
                }
            }
            record("issue", 0, "", asked);
        } else if (what < 9) {
            std::vector<int> flying;
            for (int i = 1; i <= kRefs; ++i) {
                if (std::string(state(images, i)) == "fetching") flying.push_back(i);
            }
            if (flying.empty()) continue;
            const int ref = flying[static_cast<std::size_t>(pick(0, static_cast<int>(flying.size()) - 1))];
            const bool allowed = ref <= kAllowed;
            // Weighted to the image, where the server may send it: 0 to 6 an image (one of them small), 7 garbage, 8 a
            // refusal, 9 and 10 the link lost.
            const int k = allowed ? pick(0, 10) : pick(7, 10);
            if (k <= 6) {
                images.deliver_blob(key(ref), k == 6 ? image(64) : big);
                record("answer", ref, "image", {});
            } else if (k == 7) {
                images.deliver_blob(key(ref), {'<', 's', 'v', 'g', '/', '>'});
                record("answer", ref, "garbage", {});
            } else if (k == 8) {
                images.deliver_refusal(key(ref), "outside-project");
                record("answer", ref, "refused", {});
            } else {
                images.deliver_unreachable(key(ref), "");
                record("answer", ref, "unreached", {});
            }
        } else {
            std::vector<int> held;
            for (int i = 1; i <= kRefs; ++i) {
                if (images.find(key(i)) != nullptr) held.push_back(i);
            }
            images.trim();
            std::vector<int> gone;
            for (const int i : held) {
                if (images.find(key(i)) == nullptr) gone.push_back(i);
            }
            const bool now = faulty && !fired && !gone.empty();
            fired = fired || now;
            record("trim", 0, "", gone, now ? gone.front() : 0);
        }
    }
    out << "\n>>\n====\n";
    if (faulty && !fired) {
        std::fprintf(stderr, "reply_images_walk: the fault never fired (no trim let anything go)\n");
        return 1;
    }
    std::printf("reply_images_walk: seed %s records %d%s\n", argv[1], records, faulty ? " (faulty)" : "");
    return out ? 0 : 1;
}
