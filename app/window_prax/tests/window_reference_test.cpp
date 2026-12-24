// The Prax window against v1.0.80's (roadmap row 4.3): for each reference (tests/fixtures/window-reference, recorded from
// v1.0.80 itself by tools/window-reference/record.sh), the same facts drawn by scripts/views/window.star at the same size,
// scale, times and fonts, on the same Prax commit's CPU renderer. The same size, and no pixel further than 8 of 255 from
// v1.0.80's on any channel, but for the rectangles named below, each with its reason.
//
//   app_window_prax_reference_test <references> [<settings layer>]
//
// A layer is the reversed witness's: v2 drawn with other settings than v1.0.80's is not v1.0.80's, and the test fails.
//
// Linux alone: a Mac sets the text in other fonts, with another antialiasing. On a difference it writes what it drew to
// <name>-<scale>x.png in its own directory.
#include "prax_window.h"
#include "session_cursor.h"
#include "starlark.h"

#include "json_lite.h"

#include "pr/compress_select.h"
#include "pr/image.h"
#include "pr/image_select.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace jl = nexus::starlark::detail;
using nexus::app::window_prax::Pixels;
using nexus::app::window_prax::PraxWindow;

constexpr float kWidth = 1000.0f, kHeight = 780.0f;
constexpr int kTolerance = 8;           // the furthest one pixel may be, of 255
constexpr std::size_t kDiffering = 1000;   // and one pixel in this many may differ at all, never a whole area by a little

// What of the window is not v1.0.80's yet, or on purpose: logical px, and why. One whose pixels are v1.0.80's by now fails
// the test until it is taken away.
struct Except {
    std::string_view name;   // the reference, or "" for every one
    float left, top, right, bottom;
    const char* why;
};
constexpr Except kExcept[] = {
    // Under every AI's conversation.
    {"", 0, 642, kWidth, kHeight, "the prompt is drawn by hand still (piece W3)"},
    {"", 25, 580, 60, 630, "the state's lights are piece W4's; their room is kept (kLights)"},
    // Pages that are not a conversation at rest.
    {"empty", 0, 0, kWidth, kHeight, "a window with no tab has no header, and its page is drawn by hand still"},
    {"busy-9", 0, 55, kWidth, kHeight, "nine lights beside the person's message (piece W4)"},
    {"session-menu", 0, 0, kWidth, kHeight, "the menu lies over the page, one shape with its tab (piece W6)"},
    {"help-sheet", 0, 0, kWidth, kHeight, "the help sheet covers the window (piece W7)"},
};

// Where the prompt begins at v1.0.80's shipped sizes: its height and the footer's padding above and below it.
constexpr float kPromptTop = 642.8f;   // 780 less 28, 81.2 and 28
// The room v1.0.80's state lights take under what stands last: 28 high, and 28.6 below it (the
// caret's room in the prompt; src/view.cpp, the strip's `above`), not a whole entry's gap.
constexpr const char* kLights = R"({"kind":"row","key":"lights","height":28,"margin_top":-16.2,"flex":"fixed"})";

int failures = 0;
std::size_t still_wrong[std::size(kExcept)] = {};   // by exception, over every picture
int not_yet = 0;   // pictures of which nothing is ported, so nothing is compared

// The reference's conversation, as v2's sync has it.
struct Conversation final : nexus::app::engine::WindowFacts {
    std::vector<nexus::app::sync::SyncedTranscriptEntry> entries;
    std::optional<nexus::app::engine::TranscriptFacts> transcript(std::uint64_t) const override {
        return nexus::app::engine::TranscriptFacts{1, 0, &entries};
    }
};

const jl::JsonValue* member(const jl::JsonValue& value, const char* name) {
    const auto* object = value.as_object();
    if (object == nullptr) return nullptr;
    const auto at = object->find(name);
    return at == object->end() ? nullptr : &at->second;
}
std::int64_t number(const jl::JsonValue& value, const char* name) {
    const auto* found = member(value, name);
    const auto* n = found != nullptr ? std::get_if<std::int64_t>(&found->data) : nullptr;
    return n != nullptr ? *n : 0;
}

void read_entries(const jl::JsonValue& facts, Conversation& out) {
    using Kind = nexus::app::sync::SyncedTranscriptKind;
    const auto* list = member(facts, "entries");
    if (list == nullptr || list->as_array() == nullptr) return;
    for (const auto& one : *list->as_array()) {
        nexus::app::sync::SyncedTranscriptEntry e;
        e.entry_seq = out.entries.size() + 1;
        const std::string kind = *member(one, "kind")->as_string();
        e.kind = kind == "person" ? Kind::Person : kind == "ai" ? Kind::Ai : kind == "tool" ? Kind::Tool
                                                             : kind == "bus" ? Kind::Bus : Kind::CommandNotice;
        e.text = *member(one, "text")->as_string();
        e.account_email_end = static_cast<std::uint32_t>(number(one, "account_email_end"));
        e.detail_start = static_cast<std::uint32_t>(number(one, "detail_start"));
        const auto* compaction = member(one, "compaction");
        e.compaction = compaction != nullptr && *compaction == jl::JsonValue(true);
        out.entries.push_back(std::move(e));
    }
}

// The state's session section (app/engine/window_sections/session.cpp): the reset's time in parts, as in UTC.
std::string session_state(const jl::JsonValue& facts) {
    const auto* session = member(facts, "session");
    if (session == nullptr) return "{}";
    jl::JsonObject out = *session->as_object();
    if (const auto* credits = member(*session, "credits")) {
        const auto at = static_cast<std::time_t>(number(*credits, "reset_at"));
        std::tm utc{};
        (void)gmtime_r(&at, &utc);
        const auto part = [](int n) { return jl::JsonValue(static_cast<std::int64_t>(n)); };
        out["credits"] = jl::JsonValue(jl::JsonObject{
            {"account", *member(*credits, "account")},
            {"resets", jl::JsonValue(jl::JsonObject{{"weekday", part(utc.tm_wday)}, {"day", part(utc.tm_mday)},
                                                    {"month", part(utc.tm_mon)}, {"year", part(utc.tm_year + 1900)},
                                                    {"hour", part(utc.tm_hour)}, {"minute", part(utc.tm_min)}})}});
    }
    return jl::json_dump(jl::JsonValue(out));
}

// A tree with the room of the lights in its transcript, if it has one.
std::string with_lights(const jl::JsonValue& view) {
    jl::JsonValue lights;
    std::string error;
    (void)jl::parse_json(kLights, lights, error);
    jl::JsonObject root = *view.as_object();
    jl::JsonArray children = *root.at("children").as_array();
    for (auto& child : children) {
        const auto* kind = member(child, "kind");
        if (kind == nullptr || *kind != jl::JsonValue(std::string("transcript"))) continue;
        jl::JsonObject node = *child.as_object();
        jl::JsonArray foot = *node.at("children").as_array();
        foot.push_back(lights);
        node["children"] = jl::JsonValue(foot);
        child = jl::JsonValue(node);
    }
    root["children"] = jl::JsonValue(children);
    return jl::json_dump(jl::JsonValue(root));
}

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Codecs {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    ~Codecs() {
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
    }
};

bool decode(const Codecs& codecs, const std::string& png, Pixels& out) {
    PrImageDecoder* decoder = prImageDecoderCreate(codecs.images);
    PrImageSource source{};
    source.memory = PrByteView{reinterpret_cast<const std::uint8_t*>(png.data()), png.size()};
    bool good = prImageDecoderOpen(decoder, source, nullptr) == PrStatus_Ok;
    if (good) {
        const PrUVec2 extent = prImageDecoderInfo(decoder)->extent;
        out.width_px = extent.x;
        out.height_px = extent.y;
        out.rgba.assign(static_cast<std::size_t>(extent.x) * extent.y * 4u, 0);
        good = prImageDecoderReadRgba8(decoder, 0, PrImageAlpha_Straight, PrImageOrientation_Identity,
                                       PrPixels{out.rgba.data(), static_cast<std::size_t>(extent.x) * 4u, extent}) ==
               PrStatus_Ok;
    }
    prImageDecoderDestroy(decoder);
    return good;
}

void write_png(const Codecs& codecs, const Pixels& p, const std::string& path) {
    const PrPixelView view{p.rgba.data(), static_cast<std::size_t>(p.width_px) * 4u, PrUVec2{p.width_px, p.height_px}};
    std::size_t size = 0;
    (void)prImageCodecSetEncode(codecs.images, {"image/png", 9}, view, nullptr, 0, &size);
    std::vector<std::uint8_t> png(size);
    if (prImageCodecSetEncode(codecs.images, {"image/png", 9}, view, png.data(), png.size(), &size) != PrStatus_Ok) return;
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(size));
}

bool of(const Except& e, const std::string& name) { return e.name.empty() || e.name == name; }

bool holds(const Except& e, float x, float y) { return x >= e.left && x < e.right && y >= e.top && y < e.bottom; }

void compare(nexus::starlark::StarlarkHost& game, const Codecs& codecs, const fs::path& dir, int scale,
             const std::string& layer) {
    const std::string name = dir.filename().string();
    const std::string what = name + " at " + std::to_string(scale) + "x";
    Pixels want;
    if (!decode(codecs, read_file(dir / (std::to_string(scale) + "x.png")), want)) {
        check(false, what + ": the reference is no picture");
        return;
    }
    jl::JsonValue facts;
    std::string error;
    if (!jl::parse_json(read_file(dir / "facts.json"), facts, error) || facts.as_object() == nullptr) {
        check(false, what + ": facts.json: " + error);
        return;
    }
    const auto& fields = *facts.as_object();
    const auto frames = std::get<std::int64_t>(fields.at("frames").data);
    const std::string state = R"({"window":{"width":1000,"height":780,"platform":"linux"},"lock":{"locked":false},)"
                              R"("link":{"ready":true},"modal":{"open":"","covers":false},"tabs":)" +
                              jl::json_dump(fields.at("tabs")) + R"(,"prompt":{"empty":true,"focused":true,"top":)" +
                              std::to_string(kPromptTop) + "},\"session\":" + session_state(facts) + "}";
    Conversation conversation;
    read_entries(facts, conversation);
    const auto made = game.call("scripts/views/window.star", "frame", "[" + state + "," + layer + "]");
    jl::JsonValue frame;
    if (!made.ok || !jl::parse_json(made.result_json, frame, error)) {
        check(false, what + ": the game's frame: " + made.error + error);
        return;
    }
    PraxWindow window(static_cast<float>(scale));
    window.set_facts(&conversation);
    if (!window.set_theme(jl::json_dump(frame.as_object()->at("theme")), error) ||
        !window.set_tree(with_lights(frame.as_object()->at("view")), error)) {
        check(false, what + ": " + error);
        return;
    }
    // v1.0.80's times: 1000 s, and 60 frames a second from there (src/offscreen.cpp OffscreenFrame::frame).
    for (std::int64_t i = 0; i < frames; ++i) {
        check(window.run(1000.0 + static_cast<double>(i) / 60.0, kWidth, kHeight, error), what + ": " + error);
    }
    Pixels got;
    if (!window.render(got, error)) {
        check(false, what + ": " + error);
        return;
    }
    check(got.width_px == want.width_px && got.height_px == want.height_px,
          what + ": " + std::to_string(got.width_px) + "x" + std::to_string(got.height_px) + ", not v1.0.80's " +
              std::to_string(want.width_px) + "x" + std::to_string(want.height_px));
    if (got.rgba.size() != want.rgba.size()) return;
    std::size_t compared = 0, wrong = 0, differing = 0;
    int worst = 0;
    std::uint32_t x0 = got.width_px, y0 = got.height_px, x1 = 0, y1 = 0;
    for (std::uint32_t y = 0; y < got.height_px; ++y) {
        for (std::uint32_t x = 0; x < got.width_px; ++x) {
            int far = 0;
            const std::size_t at = (static_cast<std::size_t>(y) * got.width_px + x) * 4u;
            for (std::size_t c = 0; c < 4; ++c) far = std::max(far, std::abs(int(got.rgba[at + c]) - int(want.rgba[at + c])));
            const float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(scale);
            const float py = (static_cast<float>(y) + 0.5f) / static_cast<float>(scale);
            bool excepted = false;
            for (std::size_t e = 0; e < std::size(kExcept); ++e) {
                if (!of(kExcept[e], name) || !holds(kExcept[e], px, py)) continue;
                excepted = true;
                if (far > kTolerance) ++still_wrong[e];
            }
            if (excepted) continue;
            ++compared;
            if (far > 0) ++differing;
            worst = std::max(worst, far);
            if (far <= kTolerance) continue;
            ++wrong;
            x0 = std::min(x0, x);
            y0 = std::min(y0, y);
            x1 = std::max(x1, x);
            y1 = std::max(y1, y);
        }
    }
    if (compared == 0) {
        std::cout << what << ": nothing of it is ported yet, and nothing is compared\n";
        ++not_yet;
        return;
    }
    std::cout << what << ": " << compared << " pixels compared, " << wrong << " further than " << kTolerance
              << ", the furthest " << worst << ", " << differing << " that differ at all\n";
    check(differing * kDiffering <= compared, what + ": too much of it differs by a little: " + std::to_string(differing));
    if (wrong == 0) return;
    check(false, what + ": not v1.0.80's in " + std::to_string(wrong) + " pixels, in (" + std::to_string(x0) + ", " +
                     std::to_string(y0) + ") to (" + std::to_string(x1) + ", " + std::to_string(y1) + ")");
    write_png(codecs, got, name + "-" + std::to_string(scale) + "x.png");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const fs::path references = argv[1];
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    const auto loaded = game.load_game_tree(NEXUS_REPO_ROOT);
    check(loaded.ok, "the game compiles: " + loaded.error);
    const Codecs codecs;
    int compared = 0;
    for (const auto& entry : fs::directory_iterator(references)) {
        if (!entry.is_directory()) continue;
        for (const int scale : {1, 2}) compare(game, codecs, entry.path(), scale, argc > 2 ? argv[2] : "{}");
        ++compared;
    }
    check(compared == 13, "the thirteen references are there: " + std::to_string(compared));
    for (std::size_t e = 0; e < std::size(kExcept); ++e) {
        check(still_wrong[e] > 0, std::string("this is v1.0.80's by now, so take it from the exceptions: ") + kExcept[e].why);
    }
    // `empty`, `help-sheet` and `session-menu` at two scales: fewer once a piece ports one, never more.
    check(not_yet <= 6, "more pictures are compared than this: " + std::to_string(not_yet) + " are not");
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "window reference: " << compared * 2 - not_yet << " pictures are v1.0.80's in what is ported, " << not_yet
              << " are not compared yet\n";
    return 0;
}
