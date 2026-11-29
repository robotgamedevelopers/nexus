// The window's record of reply images (src/reply_images.h) driven through a seeded walk of draws, asks, answers and
// trims, each step recorded for ReplyImagesTrace.tla, which checks it against ReplyImages.tla. The server is a fake
// that answers each ask as the model's environment may: an image only for the images it may send, and for any image a
// refusal, an unreachable ssh, or bytes that are no image. No time (the walk counts frames), no sockets, no files.
//
//   reply_images_walk <seed> <steps> <out.tla> [--faulty-recheck | --faulty-cap | --faulty-retry]

#include "reply_images.h"

#include "../image_fixtures.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus;

constexpr int kRefs = 12;        // the images the walk draws: 1..kRefs
constexpr int kAllowed = 10;     // the server may send 1..kAllowed

ImageRef ref(int i) { return {1, "/ai/rowan/working/" + std::to_string(i) + ".png"}; }

int index(const ImageRef& r) {
    for (int i = 1; i <= kRefs; ++i)
        if (ref(i) == r) return i;
    return 0;
}

const char* state(const ReplyImages& images, int i) {
    const ImageSlot* s = images.find(ref(i));
    if (s == nullptr) return "none";
    switch (s->state) {
    case ImageState::Wanted: return "wanted";
    case ImageState::Fetching: return "fetching";
    case ImageState::Shown: return "shown";
    case ImageState::Refused: return "refused";
    }
    return "none";
}

std::string set(const std::vector<ImageRef>& refs) {
    std::string out = "{";
    for (std::size_t i = 0; i < refs.size(); ++i) out += (i ? ", " : "") + std::to_string(index(refs[i]));
    return out + "}";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: reply_images_walk <seed> <steps> <out.tla> [--faulty-recheck|--faulty-cap|--faulty-retry]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    ReplyImages images;
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-recheck")) images.fault = ReplyImages::Fault::NoRecheck;
        else if (!std::strcmp(argv[i], "--faulty-cap")) images.fault = ReplyImages::Fault::NoCap;
        else if (!std::strcmp(argv[i], "--faulty-retry")) images.fault = ReplyImages::Fault::EndlessRetry;
        else return 2;
    }
    // Images of 9.5 MiB, so that eight shown pass the 64 MiB held and a trim lets some go.
    std::string big = test::pngHeader(64, 64);
    big.resize(kMaxImageBytes - 512 * 1024);

    out << "---- MODULE ReplyImagesTraceData ----\nRefCount == " << kRefs << "\nAllowedCount == " << kAllowed
        << "\nTraceTries == " << ReplyImages::kMaxTries << "\nTraceInFlight == " << ReplyImages::kMaxInFlight
        << "\nTrace == <<\n";
    std::uint64_t frame = 1;
    bool first = true;
    const auto record = [&](const std::string& op, int r, const std::string& kind, const std::string& refs) {
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", ref |-> " << r << ", kind |-> \"" << kind
            << "\", refs |-> " << refs << ", slot |-> <<";
        for (int i = 1; i <= kRefs; ++i) out << (i > 1 ? ", " : "") << '"' << state(images, i) << '"';
        out << ">>, tries |-> <<";
        for (int i = 1; i <= kRefs; ++i) {
            const ImageSlot* s = images.find(ref(i));
            out << (i > 1 ? ", " : "") << (s ? s->tries : 0);
        }
        out << ">>]";
        first = false;
    };
    record("init", 0, "", "{}");
    for (int step = 0; step < steps; ++step) {
        ++frame;
        const int pick = std::uniform_int_distribution<int>(0, 9)(rng);
        if (pick < 4) {
            const int r = std::uniform_int_distribution<int>(1, kRefs)(rng);
            images.want(ref(r), frame);
            record("want", r, "", "{}");
        } else if (pick < 6) {
            record("issue", 0, "", set(images.issue()));
        } else if (pick < 9) {
            std::vector<int> flying;
            for (int i = 1; i <= kRefs; ++i)
                if (std::string(state(images, i)) == "fetching") flying.push_back(i);
            if (flying.empty()) continue;
            const int r = flying[std::uniform_int_distribution<std::size_t>(0, flying.size() - 1)(rng)];
            const bool allowed = r <= kAllowed;
            // Weighted to the image, where the server may send it: 0 to 6 an image (one of them a pixel), 7 garbage, 8
            // a refusal, 9 and 10 the ssh failing.
            const int k = allowed ? std::uniform_int_distribution<int>(0, 10)(rng) : std::uniform_int_distribution<int>(6, 10)(rng);
            if (k <= 6) {
                images.answer(ref(r), ImageAnswer::Bytes, !allowed ? "not an image" : k == 6 ? test::onePixelPng() : big);
                record("answer", r, allowed ? "image" : "garbage", "{}");
            } else if (k == 7) {
                images.answer(ref(r), ImageAnswer::Bytes, "<svg onload=\"x()\"/>");
                record("answer", r, "garbage", "{}");
            } else if (k == 8) {
                images.answer(ref(r), ImageAnswer::Refused, "outside the AI's working directory");
                record("answer", r, "refused", "{}");
            } else {
                images.answer(ref(r), ImageAnswer::Unreached, "ssh: Connection refused");
                record("answer", r, "unreached", "{}");
            }
        } else {
            record("trim", 0, "", set(images.trim(frame)));
        }
    }
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
