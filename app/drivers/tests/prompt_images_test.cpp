// The pictures of a prompt: how each is made to fit, how each harness is given them, and what waits while they are read
// (image_fit.h, prompt_images.cpp). Each states v1.0.80's behaviour: drivers/rpc/nexus_rpc/image_fit.py and backends.py
// 405-575, drivers/claude/src/images.ts. No tool, thread or real time; files only in the test's own directory.
#include "grok_rig.h"
#include "image_fit.h"
#include "png_scale.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace {

using namespace nexus::app::drivers;
using namespace nexus::app::drivers::grok_rig;
namespace fs = std::filesystem;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

constexpr const char* kEnd = R"({"stopReason":"end_turn"})";
constexpr const char* kHex = "0123456789abcdef01234567";

// The bytes of a picture of this kind and size by its header; `bytes` long.
ImageBytes picture(const std::string& kind, std::uint32_t w, std::uint32_t h, std::size_t bytes = 64) {
    ImageBytes out;
    if (kind == "image/jpeg") {
        out = {0xff, 0xd8, 0xff, 0xc0, 0x00, 0x11, 0x08, std::uint8_t(h >> 8), std::uint8_t(h), std::uint8_t(w >> 8),
               std::uint8_t(w)};
    } else {
        out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R',
               std::uint8_t(w >> 24), std::uint8_t(w >> 16), std::uint8_t(w >> 8), std::uint8_t(w),
               std::uint8_t(h >> 24), std::uint8_t(h >> 16), std::uint8_t(h >> 8), std::uint8_t(h)};
    }
    out.resize(std::max(out.size(), bytes));
    return out;
}
PromptImage image(const std::string& kind, std::uint32_t w, std::uint32_t h, std::size_t bytes = 64) {
    return PromptImage{"incoming/x/a", kind, picture(kind, w, h, bytes), w, h};
}

// A scaler whose picture has `per_pixel` bytes a pixel, a JPEG a tenth of it; without `jpeg` it writes PNG alone.
ImageScaler fake(double per_pixel, bool jpeg, std::vector<std::string>* tries = nullptr) {
    return [=](const ImageBytes& in, const std::string&, std::uint32_t side, const std::string& to) {
        if (tries) tries->push_back(to.substr(6) + " " + std::to_string(side));
        if (to == "image/jpeg" && !jpeg) return ImageBytes{};
        std::string kind;
        std::uint32_t w = 0, h = 0;
        bool known = false;
        (void)image_kind_and_extent(in, kind, w, h, known);
        const double k = std::min(1.0, double(side) / std::max(w, h));
        const auto sw = std::uint32_t(w * k + 0.5), sh = std::uint32_t(h * k + 0.5);
        return picture(to, sw, sh, std::size_t(per_pixel * sw * sh * (to == "image/jpeg" ? 0.1 : 1.0)));
    };
}

void a_picture_is_made_to_fit() {
    const auto fits = [](const PromptImage& im, std::size_t budget, const ImageScaler& s) {
        auto got = fit_image(im, budget, s);
        CHECK(std::holds_alternative<PromptImage>(got));
        return std::get<PromptImage>(got);
    };
    CHECK(fits(image("image/png", 2000, 1500), kImageBytes, {}).bytes == picture("image/png", 2000, 1500));
    const auto wide = fits(image("image/png", 9000, 3000), kImageBytes, fake(0.5, true));
    CHECK(wide.width == 2000 && wide.height == 667 && wide.kind == "image/png");
    std::vector<std::string> tries;
    const auto heavy = fits(image("image/png", 4000, 4000), kImageBytes, fake(3, true, &tries));
    CHECK(heavy.kind == "image/jpeg" && heavy.width == 2000 && tries == std::vector<std::string>({"png 2000", "jpeg 2000"}));
    CHECK(fits(image("image/jpeg", 100, 100, 6u << 20), kImageBytes, fake(0.5, true)).kind == "image/jpeg");
    // No tool that writes JPEG: a smaller PNG instead.
    const auto png = fits(image("image/png", 4000, 4000), kImageBytes, fake(3, false));
    CHECK(png.kind == "image/png" && png.width < 2000 && png.bytes.size() <= kImageBytes);
    const auto why = [](const PromptImage& im, const ImageScaler& s) {
        auto got = fit_image(im, kImageBytes, s);
        CHECK(std::holds_alternative<std::string>(got));
        return std::get<std::string>(got);
    };
    CHECK(why(image("image/jpeg", 4000, 4000), png_scaler()) == "no image tool on this machine could read this JPEG");
    CHECK(why(image("image/png", 16385, 16384), fake(1, true)).find("past the 268435456 pixels nexus scales") != std::string::npos);
    // A real one, by nexus's own PNG scaler.
    Rgba big;
    big.width = 2400;
    big.height = 1200;
    big.data.assign(std::size_t{4} * big.width * big.height, 200);
    PromptImage real{"r", "image/png", encode_png(big), big.width, big.height};
    const auto small = fits(real, kImageBytes, png_scaler());
    Rgba back;
    CHECK(small.width == 2000 && small.height == 1000 && decode_png(small.bytes.data(), small.bytes.size(), back).is_ok());
    CHECK(back.width == 2000 && back.data[0] == 200);
    std::printf("  PASS a_picture_is_made_to_fit\n");
}

void a_prompts_pictures_share_its_bytes() {
    const ImageLoader held = [](PromptImage&) { return true; };
    PromptImages read;
    for (int i = 0; i < 5; ++i) read.images.push_back(image("image/jpeg", 1000, 1000, 3'500'000));
    const auto out = fit_prompt_images(read, held, fake(20, true));
    std::size_t together = 0;
    for (const auto& im : out.images) together += im.bytes.size();
    CHECK(out.images.size() == 5 && out.refused.empty() && out.scaled.size() == 5 && together <= kPromptImageBytes);
    CHECK(together / 3 * 4 + 100'000 < max_write_line_bytes(Harness::Codex));
    CHECK(out.scaled[0].find("is 1000 x 1000 pixels and 3500000 bytes; it was attached scaled to") != std::string::npos);
    const auto none = fit_prompt_images(PromptImages{{image("image/png", 9000, 3000)}, {}, {}}, held, {});
    CHECK(none.images.empty() && none.refused.size() == 1);
    std::printf("  PASS a_prompts_pictures_share_its_bytes\n");
}

struct Room {
    fs::path path;
    Room() : path(fs::current_path() / "prompt-images-room") {
        fs::remove_all(path);
        fs::create_directories(path / "incoming" / kHex);
        path = fs::canonical(path);
    }
    ~Room() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string put(const std::string& name, const ImageBytes& bytes) const {
        std::ofstream(path / "incoming" / kHex / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return "incoming/" + std::string(kHex) + "/" + name + "\n";
    }
};

void what_is_read_and_what_is_refused() {
    Room room;
    const std::string prompt = room.put("a.png", picture("image/png", 10, 10)) +
                               room.put("b.txt", ImageBytes{'h', 'i'}) +
                               room.put("c.png", ImageBytes{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0}) +
                               room.put("d.jpg", picture("image/jpeg", 9, 9)) + "look";
    CHECK(names_incoming(prompt) && !names_incoming("see incoming/short/x"));
    const auto got = read_prompt_images(prompt, room.path.string());
    CHECK(got.images.size() == 2 && got.images[0].kind == "image/png" && got.images[1].kind == "image/jpeg");
    // None of its bytes is held until its turn; one changed or gone meanwhile is refused by name.
    CHECK(got.images[0].bytes.empty());
    const auto load = image_loader(room.path.string());
    PromptImage a = got.images[0];
    CHECK(load(a) && a.bytes == picture("image/png", 10, 10));
    fs::remove(room.path / "incoming" / kHex / "a.png");
    const auto given = fit_prompt_images(got, load, {});
    CHECK(given.images.size() == 1 && given.images[0].kind == "image/jpeg" && given.refused.size() == 2);
    CHECK(got.refused.size() == 1 && got.refused[0].find("c.png is a damaged PNG: no size could be read") != std::string::npos);
    std::string many;
    for (int i = 10; i < 32; ++i) many += room.put(std::to_string(i) + ".png", picture("image/png", 5, 5));
    const auto past = read_prompt_images(many, room.path.string());
    CHECK(past.images.size() == kImageCount && past.refused.size() == 2);
    std::printf("  PASS what_is_read_and_what_is_refused\n");
}

// A screenshot of a whole Retina display, 2880 x 1864: every harness is given it, no side over 2,000, and the AI is told.
void each_harness_is_given_them_in_its_form() {
    Room room;
    Rgba screen;
    screen.width = 2880;
    screen.height = 1864;
    screen.data.assign(std::size_t{4} * screen.width * screen.height, 90);
    const std::string prompt = room.put("a.png", encode_png(screen)) + "what is it?";
    const auto line = [&](Harness h, bool steer, const char* says = R"({"promptCapabilities":{"image":true}})") {
        HarnessAdapter a(h);
        a.set_image_scope(CodexImageScope{room.path.string(), "", {}});
        std::vector<proto::DriverMessage> evs;
        if (h == Harness::Grok || h == Harness::Antigravity) {
            CHECK(a.feed_vendor_line(R"({"jsonrpc":"2.0","id":1,"result":{"agentCapabilities":)" + std::string(says) + "}}", 0,
                                     evs, 1).is_ok());
        }
        return steer ? a.encode_steer(3, 1, 1, "sid", prompt) : a.encode_turn_start(3, 1, "sid", prompt);
    };
    const char* scaled = "a.png is 2880 x 1864 pixels and ";
    const char* to = "it was attached scaled to 2000 x 1294 (PNG, ";
    const auto given = [&](const std::string& l, const char* form) {
        return l.find(form) != std::string::npos && l.find(scaled) != std::string::npos && l.find(to) != std::string::npos;
    };
    for (const bool steer : {false, true}) {
        const auto claude = line(Harness::Claude, steer);
        CHECK(given(claude, R"("media_type":"image/png")") && claude.find("what is it?") < claude.find(R"("media_type")"));
        CHECK(given(line(Harness::Codex, steer), R"("url":"data:image/png;base64,)"));
        const auto muse = line(Harness::Muse, steer);
        CHECK(given(muse, R"("mediaType":"image/png")") && muse.find(R"("width":2000)") != std::string::npos);
        CHECK(given(line(Harness::Antigravity, steer), R"("mimeType":"image/png")"));
    }
    CHECK(given(line(Harness::Grok, false), R"("mimeType":"image/png")"));
    // One that says it takes none is told so, and given the path; a message into Grok's running turn is text alone, as v1's.
    const auto none = line(Harness::Grok, false, "{}");
    CHECK(none.find("mimeType") == std::string::npos && none.find("a.png: this harness takes no images from nexus") != std::string::npos);
    const auto into = line(Harness::Grok, true);
    CHECK(into.find("mimeType") == std::string::npos && into.find("(nexus:") == std::string::npos && into.find("what is it?") != std::string::npos);
    std::printf("  PASS each_harness_is_given_them_in_its_form\n");
}

struct Waiting {
    std::vector<std::pair<std::string, std::function<void(PromptImages)>>> jobs;
    void on(Rig& r) {
        r.mgr->set_image_fitter([this](DriverSessionManager::PromptImagesJob job, std::function<void(PromptImages)> done) {
            jobs.emplace_back(job.prompt, std::move(done));
            return true;
        });
    }
    void read(std::size_t i, PromptImages images = {}) {
        auto done = std::move(jobs[i].second);
        done(std::move(images));
    }
};

void a_prompt_waits_for_its_pictures_and_keeps_its_place() {
    Room room;
    Rig r(Harness::Antigravity, {}, room.path.string());
    Waiting w;
    w.on(r);
    const std::string with = room.put("a.png", picture("image/png", 9000, 3000)) + "FIRST";
    CHECK(r.ok && r.submit(with) && r.submit("SECOND"));
    CHECK(w.jobs.size() == 1 && r.wrote("FIRST") == 0 && r.wrote("SECOND") == 0 && r.snap().queue.size() == 2);
    PromptImages got;
    got.images.push_back(image("image/png", 2000, 667));
    got.refused.push_back("incoming/x/b.jpg could not be given as an image: no image tool on this machine could read this JPEG");
    w.read(0, got);
    CHECK(r.poll() && r.wrote("FIRST") == 1 && r.wrote(R"("mimeType":"image/png")") == 1 && r.wrote("SECOND") == 0);
    // The person is told of the one that was not given.
    bool told = false;
    for (const auto& t : r.snap().transcript)
        told = told || t.text.find("A pasted image was not given to antigravity as an image: incoming/x/b.jpg") != std::string::npos;
    CHECK(told);
    // Steers: the second waits behind the first's pictures; a turn that ends gives both to the next, in order.
    CHECK(r.answer(kEnd) && r.poll() && r.wrote("SECOND") == 1);
    std::printf("  PASS a_prompt_waits_for_its_pictures_and_keeps_its_place\n");
}

void a_steer_waits_too_and_a_dropped_ones_answer_goes_nowhere() {
    Room room;
    Rig r(Harness::Claude, {}, room.path.string());
    CHECK(r.ok && r.submit("work"));
    Waiting w;
    w.on(r);
    const std::string with = room.put("a.png", picture("image/png", 10, 10)) + "ONE";
    CHECK(r.mgr->steer_open_turn("s", with, true).is_ok() && r.mgr->steer_open_turn("s", "TWO", true).is_ok());
    CHECK(r.poll() && r.wrote("ONE") == 0 && r.wrote("TWO") == 0 && w.jobs.size() == 1);
    w.read(0);
    CHECK(r.wrote("ONE") == 1 && r.wrote("TWO") == 1 && r.answer(kEnd));
    CHECK(r.submit(with + " again") && w.jobs.size() == 2 && r.mgr->blank_slate("s").is_ok());
    w.read(1);
    CHECK(r.poll() && r.snap().open_turn == 0 && r.wrote("again") == 0);
    CHECK(r.submit("plain") && r.wrote("plain") == 1);
    // The same words again, after the stop, are read again: never the old answer.
    CHECK(r.answer(kEnd) && r.submit(with + " again") && w.jobs.size() == 3);
    std::printf("  PASS a_steer_waits_too_and_a_dropped_ones_answer_goes_nowhere\n");
}

// The empty Enter with prompts queued, one with a picture: it goes into the turn, joined, once that is read, and the turn is
// not stopped for it. A turn that ends first gives the next one all of them, joined.
void the_queue_is_taken_once_its_pictures_are_read() {
    Room room;
    for (const bool ends : {false, true}) {
        Rig r(Harness::Claude, {}, room.path.string());
        Waiting w;
        w.on(r);
        CHECK(r.ok && r.submit("work"));
        const std::string with = room.put("a.png", picture("image/png", 10, 10)) + "ONE";
        CHECK(r.submit(with) && r.submit("TWO") && r.snap().queue.size() == 2 && w.jobs.empty());
        CHECK(r.mgr->take_queue("s", "\n\n", r.now += 10).is_ok() && r.poll());
        CHECK(w.jobs.size() == 1 && r.wrote("ONE") == 0 && r.wrote("interrupt") == 0 && r.snap().queue.size() == 2);
        if (ends) CHECK(r.answer(kEnd) && r.snap().open_turn == 0 && r.wrote("ONE") == 0);
        PromptImages got;
        got.images.push_back(image("image/png", 10, 10));
        w.read(0, got);
        CHECK(r.poll() && r.wrote("ONE") == 1 && r.wrote("TWO") == 1 && r.wrote("ONE\\n\\nTWO") == 1 && r.wrote("media_type") == 1);
        CHECK(r.wrote("interrupt") == 0 && r.snap().queue.empty() && r.snap().open_turn != 0);
    }
    // A message with a picture of its own meanwhile: both go, and nothing is stopped.
    Rig r(Harness::Claude, {}, room.path.string());
    Waiting w;
    w.on(r);
    CHECK(r.ok && r.submit("work"));
    CHECK(r.submit(room.put("a.png", picture("image/png", 10, 10)) + "ONE") && r.submit("TWO"));
    CHECK(r.mgr->take_queue("s", "\n\n", r.now += 10).is_ok());
    CHECK(r.mgr->steer_open_turn("s", room.put("b.png", picture("image/png", 9, 9)) + "THREE", true).is_ok() && w.jobs.size() == 2);
    w.read(0);
    CHECK(r.wrote("THREE") == 0 && r.wrote("ONE") == 0);    // the answer for what is not waited for now goes nowhere
    w.read(1);
    CHECK(r.wrote("THREE") == 1 && w.jobs.size() == 3);
    w.read(2);
    CHECK(r.poll() && r.wrote("ONE\\n\\nTWO") == 1 && r.wrote("interrupt") == 0 && r.snap().queue.empty());
    // Another AI's message is on its way into the turn first, its picture still being read: the queue goes in behind it,
    // with a picture of its own or with none, and nothing is stopped.
    for (const bool pictured : {false, true}) {
        Rig b(Harness::Claude, {}, room.path.string());
        Waiting wb;
        wb.on(b);
        CHECK(b.ok && b.submit("work"));
        CHECK(b.mgr->steer_open_turn("s", room.put("b.png", picture("image/png", 9, 9)) + "PEER", false).is_ok() && wb.jobs.size() == 1);
        CHECK(b.submit((pictured ? room.put("a.png", picture("image/png", 10, 10)) : std::string()) + "ONE") && b.submit("TWO"));
        CHECK(b.mgr->take_queue("s", "\n\n", b.now += 10).is_ok() && b.poll());
        CHECK(b.wrote("interrupt") == 0 && b.wrote("ONE") == 0 && wb.jobs.size() == 1 && b.snap().queue.size() == 2);
        wb.read(0);
        CHECK(b.wrote("PEER") == 1 && wb.jobs.size() == (pictured ? 2u : 1u));
        if (pictured) {
            CHECK(b.wrote("ONE") == 0);
            wb.read(1);
        }
        CHECK(b.poll() && b.wrote("ONE\\n\\nTWO") == 1 && b.wrote("PEER") == 1 && b.wrote("interrupt") == 0 && b.snap().queue.empty());
    }
    std::printf("  PASS the_queue_is_taken_once_its_pictures_are_read\n");
}

// A goal goes into Claude's turn by itself, ahead of what is queued; never ahead of a message on its way there, whose picture
// is being read. It goes in after it, once, and what was sent after the goal stays behind it.
void a_goal_goes_after_the_picture_before_it() {
    Room room;
    const std::string goal = "/goal win";
    const auto at = [](const Rig& r, const std::string& words) {
        for (std::size_t i = 0; i < r.written.size(); ++i)
            if (r.written[i].find(words) != std::string::npos) return static_cast<int>(i);
        return -1;
    };
    const std::string with = room.put("a.png", picture("image/png", 10, 10)) + "ONE";
    for (const bool ends : {false, true}) {
        Rig r(Harness::Claude, {}, room.path.string());
        Waiting w;
        w.on(r);
        CHECK(r.ok && r.submit("work") && r.submit(with) && r.mgr->take_queue("s", "\n\n", r.now += 10).is_ok());
        CHECK(r.mgr->set_goal("s", "win", 1000, r.now += 10).is_ok() && r.submit("AFTER"));
        CHECK(r.poll() && r.wrote(goal) == 0 && r.wrote("ONE") == 0 && w.jobs.size() == 1);
        if (ends) CHECK(r.answer(kEnd) && r.wrote(goal) == 0 && w.jobs.size() == 1);
        w.read(0);
        CHECK(r.poll() && r.wrote("ONE") == 1 && r.wrote("AFTER") == 0 && r.wrote("interrupt") == 0);
        if (ends) CHECK(r.wrote(goal) == 0 && r.answer(kEnd));      // each is a turn of its own then
        CHECK(r.wrote(goal) == 1 && at(r, "ONE") < at(r, goal));
        CHECK(r.answer(kEnd) && r.wrote(goal) == 1 && r.wrote("AFTER") == 1 && at(r, goal) < at(r, "AFTER"));
    }
    // Another AI's message whose picture is being read stands before it the same way.
    Rig r(Harness::Claude, {}, room.path.string());
    Waiting w;
    w.on(r);
    CHECK(r.ok && r.submit("work") && r.mgr->steer_open_turn("s", with, false).is_ok());
    CHECK(r.mgr->set_goal("s", "win", 1000, r.now += 10).is_ok() && r.poll() && r.wrote(goal) == 0);
    w.read(0);
    CHECK(r.poll() && r.wrote("ONE") == 1 && r.wrote(goal) == 1 && at(r, "ONE") < at(r, goal) && r.snap().queue.empty());
    CHECK(r.answer(kEnd) && r.wrote(goal) == 1);
    // And what the person then sends and asks to be taken stands behind both.
    Rig b(Harness::Claude, {}, room.path.string());
    Waiting wb;
    wb.on(b);
    CHECK(b.ok && b.submit("work") && b.mgr->steer_open_turn("s", with, false).is_ok());
    CHECK(b.mgr->set_goal("s", "win", 1000, b.now += 10).is_ok() && b.submit("AFTER"));
    CHECK(b.mgr->take_queue("s", "\n\n", b.now += 10).is_ok() && b.poll() && b.wrote("interrupt") == 0 && b.wrote(goal) == 0);
    wb.read(0);
    CHECK(b.poll() && b.wrote(goal) == 1 && b.wrote("AFTER") == 1 && b.wrote("interrupt") == 0 && b.snap().queue.empty());
    CHECK(at(b, "ONE") < at(b, goal) && at(b, goal) < at(b, "AFTER"));
    std::printf("  PASS a_goal_goes_after_the_picture_before_it\n");
}

// A request a usage limit cut goes on first with the next prompt (limit_moves.cpp), and with its picture again.
void a_request_a_limit_cut_has_its_picture_again() {
    Room room;
    Rig r(Harness::Claude, {}, room.path.string());
    Waiting w;
    w.on(r);
    const std::string with = room.put("a.png", picture("image/png", 10, 10)) + "ONE";
    PromptImages got;
    got.images.push_back(image("image/png", 10, 10));
    CHECK(r.ok && r.submit(with) && w.jobs.size() == 1);
    w.read(0, got);
    CHECK(r.poll() && r.wrote("ONE") == 1 && r.wrote("media_type") == 1);
    CHECK(r.say(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour"}})"));
    r.prompts.clear();
    CHECK(r.say(R"({"type":"result","subtype":"error_during_execution","is_error":true})"));
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.snap().queue[0].unfinished && w.jobs.size() == 1);
    CHECK(r.submit("NEXT") && r.poll() && w.jobs.size() == 2 && r.wrote("ONE") == 1 && r.wrote("NEXT") == 0);
    CHECK(r.snap().queue.size() == 2 && r.snap().queue[0].unfinished);
    w.read(1, got);
    CHECK(r.poll() && r.wrote("ONE") == 2 && r.wrote("media_type") == 2 && r.wrote("NEXT") == 0);
    CHECK(r.answer(kEnd) && r.wrote("NEXT") == 1 && r.wrote("ONE") == 2 && r.snap().queue.empty());
    std::printf("  PASS a_request_a_limit_cut_has_its_picture_again\n");
}

void a_steer_that_waits_outlives_the_server() {
    Room room;
    Rig r(Harness::Claude, {}, room.path.string());
    CHECK(r.ok && r.submit("work"));
    Waiting w;
    w.on(r);
    const std::string with = room.put("a.png", picture("image/png", 10, 10)) + "ONE";
    CHECK(r.mgr->steer_open_turn("s", with, true).is_ok() && r.mgr->steer_open_turn("s", "TWO", false).is_ok());
    CHECK(r.server_dies());
    // The cut turn is gone on with first; then both, in their order.
    CHECK(r.snap().queue.size() == 3 && r.snap().queue[0].is_wake && r.snap().queue[1].text == with && !r.snap().queue[1].is_peer);
    CHECK(r.snap().queue[2].text == "TWO" && r.snap().queue[2].is_peer && r.wrote("ONE") == 0);
    // One that was written is not in the record any more: it is sent once.
    Rig sent(Harness::Claude, {}, room.path.string());
    CHECK(sent.ok && sent.submit("work"));
    Waiting s;
    s.on(sent);
    CHECK(sent.mgr->steer_open_turn("s", with, true).is_ok());
    s.read(0);
    CHECK(sent.wrote("ONE") == 1 && sent.server_dies());
    CHECK(sent.snap().queue.size() == 1 && sent.snap().queue[0].is_wake);
    std::printf("  PASS a_steer_that_waits_outlives_the_server\n");
}

#if !defined(_WIN32)
void any_number_of_folders_takes_one_descriptor() {
    Room room;
    std::string prompt;
    for (int i = 0; i < 300; ++i) {
        char hex[32];
        std::snprintf(hex, sizeof hex, "%024x", i);
        fs::create_directories(room.path / "incoming" / hex);
        prompt += "incoming/" + std::string(hex) + "/a.png\n";
    }
    struct rlimit was{};
    CHECK(::getrlimit(RLIMIT_NOFILE, &was) == 0);
    struct rlimit few = was;
    few.rlim_cur = 64;
    CHECK(::setrlimit(RLIMIT_NOFILE, &few) == 0);
    prompt += room.put("last.png", picture("image/png", 5, 5));
    const auto got = read_prompt_images(prompt, room.path.string());
    CHECK(::setrlimit(RLIMIT_NOFILE, &was) == 0);
    CHECK(got.images.size() == 1);
    int asked = 0;
    CHECK(read_prompt_images(prompt, room.path.string(), [&asked] { return ++asked > 3; }).images.empty() && asked == 4);
    // Out of time while a folder is listed: said, never only silent.
    for (int i = 0; i < 50; ++i) (void)room.put("x" + std::to_string(i), ImageBytes{'x'});
    asked = 0;
    const auto cut = read_prompt_images(prompt, room.path.string(), [&asked] { return ++asked > 10; });
    CHECK(asked == 11 && cut.images.empty() && cut.refused.size() == 1);
    std::printf("  PASS any_number_of_folders_takes_one_descriptor\n");
}
#endif

} // namespace

int main() {
    a_picture_is_made_to_fit();
    a_prompts_pictures_share_its_bytes();
    what_is_read_and_what_is_refused();
    each_harness_is_given_them_in_its_form();
    a_prompt_waits_for_its_pictures_and_keeps_its_place();
    a_steer_waits_too_and_a_dropped_ones_answer_goes_nowhere();
    the_queue_is_taken_once_its_pictures_are_read();
    a_goal_goes_after_the_picture_before_it();
    a_request_a_limit_cut_has_its_picture_again();
    a_steer_that_waits_outlives_the_server();
#if !defined(_WIN32)
    any_number_of_folders_takes_one_descriptor();
#endif
    std::printf("prompt images: all passed\n");
    return 0;
}
