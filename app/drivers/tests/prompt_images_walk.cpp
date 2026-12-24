// A seeded walk of the real session manager over prompts and steers that name pictures, for models/PromptImagesTrace.tla.
// Usage: walk <seed> <steps> <out.tla> [--faulty-unread]: no fitter is set, so nothing waits for its pictures.
#include "grok_rig.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

namespace {

using namespace nexus::app::drivers;

// Each prompt says its own number, so what was written and what waits can be read back.
int number_in(const std::string& text) {
    const auto at = text.find("NO-");
    return at == std::string::npos ? 0 : std::atoi(text.c_str() + at + 3);
}
std::string words(int n, bool pic) {
    char hex[32];
    std::snprintf(hex, sizeof hex, "%024x", n);
    return (pic ? "incoming/" + std::string(hex) + "/shot.png\n" : std::string()) + "NO-" + std::to_string(n) + ".";
}
template <typename Items, typename Get>
std::string seq(const Items& items, Get get) {
    std::ostringstream out;
    out << "<<";
    bool first = true;
    for (const auto& i : items) {
        out << (first ? "" : ", ") << get(i);
        first = false;
    }
    out << ">>";
    return out.str();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::uint64_t rng = std::strtoull(argv[1], nullptr, 10) * 0x9e3779b97f4a7c15ULL + 1;
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const bool unread = argc > 4 && std::string(argv[4]) == "--faulty-unread";
    if (argc > 4 && !unread) return 2;
    const auto roll = [&rng](std::uint64_t n) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return static_cast<int>(rng % n);
    };
    // Grok's steer has a line of its own and no rule about when one may go: only this module's waits are walked.
    grok_rig::Rig r(Harness::Grok);
    if (!r.ok || !r.submit("boot") || r.prompts.empty() || !r.answer(R"({"stopReason":"end_turn"})")) return 1;
    std::map<int, std::function<void(PromptImages)>> asked;
    const auto fitter = [&] {
        if (unread) return;
        r.mgr->set_image_fitter([&asked](DriverSessionManager::PromptImagesJob job, std::function<void(PromptImages)> done) {
            asked[number_in(job.prompt)] = std::move(done);
            return true;
        });
    };
    fitter();
    std::vector<std::string> trace;
    int n = 0;
    std::map<int, bool> pictured;
    const auto record = [&](const std::string& op, int id, bool pic) {
        const SessionSnapshot& s = r.snap();
        std::vector<int> out;
        bool right = true;
        for (const auto& w : r.written) {
            if (w.find("session/prompt") == std::string::npos && w.find("_x.ai/interject") == std::string::npos) continue;
            const int k = number_in(w);
            if (k == 0) continue;
            out.push_back(k);
            // The answer for k says so in the text (as a picture given smaller is told of).
            right = right && (w.find("PIC-") != std::string::npos) == pictured[k] &&
                    (!pictured[k] || w.find("PIC-" + std::to_string(k) + ".") != std::string::npos);
        }
        const auto same = [](int k) { return k; };
        const auto text_of = [](const auto& p) { return number_in(p.text); };
        std::ostringstream line;
        line << "[op |-> \"" << op << "\", id |-> " << id << ", pic |-> " << (pic ? "TRUE" : "FALSE")
             << ", q |-> " << seq(s.queue, text_of) << ", st |-> " << seq(s.pending_steers, text_of) << ", open |-> "
             << (s.open_turn != 0 ? "TRUE" : "FALSE") << ", job |-> " << number_in(r.mgr->images_awaited("s"))
             << ", out |-> " << seq(out, same) << ", right |-> " << (right ? "TRUE" : "FALSE") << "]";
        trace.push_back(line.str());
    };
    for (std::size_t tries = 0; trace.size() < steps && tries < steps * 40; ++tries) {
        bool good = true;
        const bool open = r.snap().open_turn != 0;
        const bool pic = roll(2) == 0;
        switch (roll(7)) {
            case 0:
                if (r.snap().queue.size() >= 3 && !r.snap().driver_down) continue;
                pictured[++n] = pic;
                good = r.submit(words(n, pic));
                for (int i = 0; i < 3 && good; ++i) good = r.poll();  // after a crash the driver boots first
                record("submit", n, pic);
                break;
            case 1:
            case 2:
                if (!open || r.snap().pending_steers.size() >= 3) continue;
                pictured[++n] = pic;
                good = r.mgr->steer_open_turn("s", words(n, pic), true, nullptr, r.now += 10).is_ok() && r.poll();
                record("steer", n, pic);
                break;
            case 3: {
                if (asked.empty()) continue;
                auto it = asked.begin();
                std::advance(it, roll(asked.size()));
                const int id = it->first;
                const auto done = std::move(it->second);
                asked.erase(it);
                PromptImages images;
                images.scaled.push_back("PIC-" + std::to_string(id));
                done(std::move(images));
                good = r.poll();
                record("answer", id, false);
                break;
            }
            case 4:
                if (!open || r.prompts.empty()) continue;
                good = r.answer(R"({"stopReason":"end_turn"})") && r.poll();
                record("ends", 0, false);
                break;
            case 5:
                if (open || r.snap().driver_down || r.snap().queue.empty() || roll(2) != 0) continue;
                good = r.mgr->blank_slate("s").is_ok() && r.mgr->end_stop_by_person("s", r.now += 10).is_ok();
                record("stop", 0, false);
                break;
            case 6:
                if (r.snap().driver_down || roll(3) != 0) continue;
                asked.clear();
                good = r.server_dies();
                fitter();
                record("crash", 0, false);
                break;
        }
        if (!good) {
            std::fprintf(stderr, "step %zu failed: %s\n", trace.size(), trace.empty() ? "" : trace.back().c_str());
            return 1;
        }
    }
    std::ofstream f(argv[3]);
    f << "------------------------ MODULE PromptImagesTraceData ------------------------\n"
         "\\* Written by app/drivers/tests/prompt_images_walk.cpp, for PromptImagesTrace.tla.\n"
         "EXTENDS TLC\n"
      << "TraceMaxSent == " << n << "\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) f << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    f << ">>\n=============================================================================\n";
    std::printf("records %zu\n", trace.size());
    return trace.empty() ? 1 : 0;
}
