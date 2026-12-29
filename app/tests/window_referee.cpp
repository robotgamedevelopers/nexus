// The referee of the window port (tools/window-reference/README.md): v2's real window engine, over the real sync, given the
// same facts as v1.0.80's window and the same keys, text and clicks at the same times (tools/window-reference/scenes.txt),
// and each picture set against v1.0.80's. It finds every difference it can and says where: whose piece that is, a person
// reads from the rectangle.
//
//   window_referee <repository> <states> <v1's pictures> <out> [<scene> ...] [--1x | --2x]
//                  [--witness | --witness-stale]
//
// A line a scene and scale: the pixels that differ at all, those further than 8 of 255, the furthest, and each separate
// place as left,top,right,bottom in logical px with its count. v2's picture goes to <out>/<scene>/<scale>x.png.
//
// It fails when a picture is not v1.0.80's outside the places tools/window-reference/not-yet.txt names for its scene (a
// pixel further than 1 of 255, the rounding of another processor), and when a place named there is v1.0.80's by now, by
// the same rule: the line is then to be taken away. A place is judged at 1x, or at the one scale its line names. It fails too when it could not judge: a record refused, a step
// not done, a window that drew nothing, a line of not-yet.txt it cannot read.
//
// The reversed runs, which must fail: --witness, v2 with another tab selected; --witness-stale, a place named that is
// v1.0.80's.
#include "app/engine/engine.h"
#include "app/engine/window_record_kinds.h"
#include "app/starlark/json_lite.h"
#include "app/sync/ai_info.h"
#include "app/sync/dashboards.h"
#include "app/sync/picker_info.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/session_cursor.h"
#include "app/sync/session_info.h"
#include "app/sync/transcript_log.h"
#include "app/tests/window_referee_png.h"
#include "app/window_prax/prax_painter.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
namespace jl = nexus::starlark::detail;
using namespace nexus::app;
using nexus::app::test::Picture;

constexpr std::uint32_t kWidth = 1000, kHeight = 780;
constexpr int kRounding = 1;   // of 255: what another processor may round otherwise
constexpr int kTile = 20;   // places nearer than this are one

double g_time = 1000.0;

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

const jl::JsonValue& at(const jl::JsonValue& v, const char* name) {
    static const jl::JsonValue none;
    const auto* object = v.as_object();
    if (object == nullptr) return none;
    const auto found = object->find(name);
    return found == object->end() ? none : found->second;
}
std::string text(const jl::JsonValue& v, const char* name) {
    const auto* s = at(v, name).as_string();
    return s != nullptr ? *s : std::string();
}
std::uint64_t number(const jl::JsonValue& v, const char* name) {
    const auto* i = std::get_if<std::int64_t>(&at(v, name).data);
    return i != nullptr ? static_cast<std::uint64_t>(*i) : 0;
}
bool flag(const jl::JsonValue& v, const char* name) {
    const auto* b = std::get_if<bool>(&at(v, name).data);
    return b != nullptr && *b;
}
const jl::JsonArray& list(const jl::JsonValue& v, const char* name) {
    static const jl::JsonArray none;
    const auto* a = at(v, name).as_array();
    return a != nullptr ? *a : none;
}

// v1's facts as the records v2's server shows a window.
bool put_facts(store::Store& st, const jl::JsonValue& facts) {
    bool stored = true;
    const auto status = st.transact([&](store::Transaction& tx) {
        const auto put = [&](const char* kind, const std::string& key, const store::Bytes& value) {
            const auto done = tx.put(kind, key, value);
            if (done.is_ok()) return;
            stored = false;
            std::fprintf(stderr, "referee: %s %s: %s\n", kind, key.c_str(), done.message().c_str());
        };
        const auto words = [](const std::string& s) { return store::Bytes(s.begin(), s.end()); };
        std::set<std::string> primary;
        std::uint64_t spare = 900;
        for (const auto& s : list(facts, "sessions")) {
            const std::uint64_t id = number(s, "id");
            const std::string key = std::to_string(id), ai = text(s, "ai");
            if (primary.insert(ai).second) put("roster", "primary:" + ai, words(key));
            put("roster", "session:" + key, words(ai));
            put(sync::kKindSessionInfo, key,
                sync::encode_session_info_record({id, ai, text(s, "harness"), text(s, "account"), text(s, "model"), text(s, "effort")}));
            if (!text(s, "name").empty()) put(sync::kKindSessionName, key, words(text(s, "name")));
            if (!text(s, "goal").empty()) put(sync::kKindSessionGoal, key, sync::encode_session_goal_record({id, text(s, "goal")}));
            if (flag(s, "compacting")) put(sync::kKindSessionCompacting, key, sync::encode_session_compacting_record(id));
            sync::ModelCatalogRecord catalog;
            catalog.harness = text(s, "harness");
            catalog.account = text(s, "account");
            for (const auto& name : list(at(s, "catalog"), "order")) {
                sync::CatalogModel model;
                model.id = *name.as_string();
                for (const auto& effort : list(at(at(s, "catalog"), "models"), model.id.c_str())) model.efforts.push_back(*effort.as_string());
                catalog.models.push_back(std::move(model));
            }
            if (!catalog.models.empty())
                put(sync::kKindModelCatalog, sync::model_catalog_key(catalog.harness, catalog.account), sync::encode_model_catalog_record(catalog));
            sync::SessionCursorRecord cursor;
            cursor.session_id = id;
            cursor.ai = ai;
            cursor.active_agents = static_cast<std::uint32_t>(number(s, "agents"));
            cursor.credits_out = flag(at(s, "credits"), "out");
            const std::uint64_t doing = number(s, "activity");   // v1: idle, busy, down, working
            cursor.activity = doing == 1 ? sync::Activity::Busy : doing == 2 ? sync::Activity::Down
                              : doing == 3 ? sync::Activity::Working : sync::Activity::Idle;
            put(sync::kKindSessionCursor, key, sync::encode_session_cursor_record(cursor));
            if (cursor.credits_out) {
                put(sync::kKindSessionCredits, key,
                    sync::encode_session_credits_record({id, true, number(at(s, "credits"), "reset_at"), text(at(s, "credits"), "account")}));
            }
            if (const auto& waiting = list(s, "queue"); !waiting.empty()) {
                store::Writer queue;   // as prompt_outbox.cpp publishes it
                queue.u8(1u);
                queue.u32(static_cast<std::uint32_t>(waiting.size()));
                for (const auto& prompt : waiting) queue.str(*prompt.as_string());
                put(sync::kKindSessionPromptQueue, key, queue.out());
            }
            sync::TranscriptHead head;
            head.session_id = id;
            head.entries_rev = 1;
            std::uint64_t seq = 0;
            for (const auto& e : list(s, "entries")) {
                sync::SyncedTranscriptEntry entry;
                entry.entry_seq = ++seq;
                entry.turn_id = (seq + 1) / 2;
                const std::string kind = text(e, "kind");
                entry.kind = kind == "person" ? sync::SyncedTranscriptKind::Person : kind == "ai" ? sync::SyncedTranscriptKind::Ai
                             : kind == "tool" ? sync::SyncedTranscriptKind::Tool : kind == "bus" ? sync::SyncedTranscriptKind::Bus
                             : sync::SyncedTranscriptKind::CommandNotice;
                entry.text = text(e, "text");
                entry.sealed = flag(e, "closed");
                entry.continues = flag(e, "continues");
                entry.peer = flag(e, "peer");
                entry.answer = flag(e, "answer");
                entry.compaction = flag(e, "compaction");
                entry.detail_start = static_cast<std::uint32_t>(number(e, "detail_start"));
                entry.account_email_end = static_cast<std::uint32_t>(number(e, "account_email_end"));
                if (entry.sealed) {
                    put(sync::kKindSessionTranscriptEntry, sync::transcript_entry_key(id, seq),
                        sync::encode_transcript_entry(id, entry, false));
                    head.sealed_count = seq;
                } else {
                    head.open_turn_id = entry.turn_id;
                    head.tail.push_back(entry);
                }
            }
            put(sync::kKindSessionTranscript, key, sync::encode_transcript_head(head));
        }
        std::uint32_t place = 0;
        for (const auto& ai : list(facts, "ais")) {
            // v2 makes each AI's first session as it starts, so an AI v1 has with none yet has an empty one here.
            const std::string name = text(ai, "name");
            if (primary.count(name) == 0) put("roster", "primary:" + name, words(std::to_string(++spare)));
            sync::AiInfoRecord info;
            info.ai = name;
            info.order = place++;
            info.can_auto_account = flag(ai, "can_auto_account");
            info.readiness = static_cast<sync::AiReadiness>(std::min<std::uint64_t>(number(ai, "readiness"), 3));
            for (const auto& a : list(ai, "accounts"))
                info.accounts.push_back({text(a, "name"), text(a, "label"), text(a, "email"), "claude", flag(a, "needs_sign_in")});
            // The one cause the scenes have: the account in use is signed out.
            if (info.readiness == sync::AiReadiness::NotReady) {
                info.cause.check = "sign_in";
                info.cause.harness = "claude";
                info.cause.account = info.accounts.empty() ? std::string() : info.accounts.front().name;
            }
            put(sync::kKindAiInfo, name, sync::encode_ai_info_record(info));
        }
        std::vector<sync::Dashboard> boards;
        for (const auto& d : list(facts, "dashboards")) boards.push_back({text(d, "name"), text(d, "url"), {}});
        if (!boards.empty()) put(sync::kKindDashboards, sync::kDashboardsKey, sync::encode_dashboards_record(boards));
        return store::Status::ok();
    });
    if (!status.is_ok()) std::fprintf(stderr, "referee: the facts were not stored: %s\n", status.message().c_str());
    return stored && status.is_ok();
}

// v2's window, driven as tools/window-reference/shot.cpp drives v1's: the same steps, and as many frames for each.
struct Window {
    store::MemFs disk;
    std::unique_ptr<store::Store> held;
    sync::MemoryChannelPair link;
    std::unique_ptr<sync::ServerSync> server;
    std::unique_ptr<engine::UnifiedWindowEngine> engine;
    Picture picture;
    float scale = 1.0f;
    int drawn = 0;
    fs::path files;       // where a step puts what it pastes
    bool broken = false;  // a frame failed, or Prax drew nothing and the hand-drawn window stood in

    bool open(const std::string& repo, const jl::JsonValue& facts, float at_scale, bool as_opened) {
        scale = at_scale;
        g_time = 1000.0;
        if (!store::Store::open(disk, "referee", store::OpenOptions{}, held).is_ok()) return false;
        if (!put_facts(*held, facts)) return false;
        sync::ServerOptions options;
        options.expose_kind = engine::local_window_record_kind;
        server = std::make_unique<sync::ServerSync>(*held, link.server_side(), std::move(options));
        if (!server->start().is_ok()) return false;
        engine::EngineConfig config;
        config.repo_root = repo;
        config.game_dir = repo;
        config.day1_bridge_nova_clis = false;
        config.local_roster_window = true;
        config.scale = scale;
        config.window_painter = window_prax::make_prax_painter();
        config.window_comfort = [] {
            engine::WindowComfort said;
            said.offscreen = true;      // as the host v1.0.80's pictures were taken with
            return said;
        };
        config.frame_time_override = [](std::uint64_t) {
            return engine::AnimationClock::Clock::time_point{} +
                   std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_time));
        };
        engine = std::make_unique<engine::UnifiedWindowEngine>(config);
        // Hide mode off, as v1's window has it until its main() has read what the person saved.
        engine->shell().set_hide_mode(false);
        if (!engine->open(&link.window_side()).ok()) return false;
        // The server's state arrives before the first frame, as v1's made-up link has it; the clock stands meanwhile.
        for (int i = 0; i < 12; ++i) {
            (void)server->tick();
            draw();
        }
        // From here the server answers nothing, as v1's made-up link: what is sent stays on its way.
        link.hold_window_to_server("sync.cmd", true);
        // The engine opens a tab of its own, "Dashboard", that v1.0.80 has not: the scene strip-as-opened holds it to that.
        // Every other scene goes without, or each header and each click in it would be judged by that one difference.
        if (!as_opened) (void)engine->shell().close_tab(1, g_time);
        // The first tab, as shot.cpp selects v1's.
        for (const auto& tab : engine->shell().tab_strip().tabs()) {
            if (tab.tab_id == 1) continue;
            (void)engine->shell().select_tab(tab.tab_id, g_time);
            break;
        }
        return true;
    }
    void draw() {
        picture.w = static_cast<std::uint32_t>(kWidth * scale);
        picture.h = static_cast<std::uint32_t>(kHeight * scale);
        const auto status = engine->render_surface_rgba("", "", "", static_cast<std::uint64_t>(drawn) + 1, picture.w, picture.h,
                                                        picture.rgba, scale, nullptr, true);
        if (!status.ok()) std::fprintf(stderr, "referee: a frame failed: %s\n", status.what.c_str());
        broken = !status.ok() || !engine->window_host()->painted();
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            g_time = 1000.0 + drawn / 60.0;
            (void)server->tick();
            draw();
            ++drawn;
        }
    }
    void pointer(ci::InputKind kind, float x, float y, std::uint32_t click = 1) {
        ci::Input e;
        e.kind = kind;
        e.x = x;
        e.y = y;
        e.clicks = kind == ci::InputKind::pointer_down || kind == ci::InputKind::pointer_up ? click : 0;
        engine->route_input(e);
    }

    static bool chord(const std::string& name, ci::Input& e) {
        // Command is Alt off the Mac, as v1's is.
        static const std::map<std::string, std::uint32_t> held{{"Shift", ci::mod::shift}, {"Control", ci::mod::control},
                                                               {"Command", ci::mod::alt}, {"Option", ci::mod::super}};
        static const std::map<std::string, std::uint32_t> keys{
            {"Enter", 0xFF0D}, {"Escape", 0xFF1B}, {"Backspace", 0xFF08}, {"Delete", 0xFFFF}, {"Tab", 0xFF09},
            {"ArrowLeft", 0xFF51}, {"ArrowUp", 0xFF52}, {"ArrowRight", 0xFF53}, {"ArrowDown", 0xFF54},
            {"Home", 0xFF50}, {"End", 0xFF57}, {"PageUp", 0xFF55}, {"PageDown", 0xFF56}};
        std::string rest = name;
        for (std::size_t plus; (plus = rest.find('+')) != std::string::npos && plus + 1 < rest.size(); rest = rest.substr(plus + 1)) {
            const auto found = held.find(rest.substr(0, plus));
            if (found == held.end()) return false;
            e.modifiers |= found->second;
        }
        if (const auto found = keys.find(rest); found != keys.end()) {
            e.key_sym = found->second;
        } else if (rest.size() == 1) {
            const char c = rest[0];
            e.key_sym = static_cast<std::uint32_t>(c >= 'A' && c <= 'Z' && (e.modifiers & ci::mod::shift) == 0 ? c - 'A' + 'a' : c);
        } else {
            return false;
        }
        return true;
    }

    bool step(const std::string& s) {
        const auto is = [&](const char* name) { return s.rfind(name, 0) == 0; };
        const std::string rest = s.find(':') == std::string::npos ? std::string() : s.substr(s.find(':') + 1);
        float x = 0, y = 0, dy = 0;
        const int numbers = std::sscanf(rest.c_str(), "%f,%f,%f", &x, &y, &dy);
        const bool pointed = is("click:") || is("double:") || is("down:") || is("move:") || is("up:");
        if ((pointed && numbers != 2) || (is("scroll:") && numbers != 3)) return false;
        if (is("frames:")) {
            frames(std::atoi(rest.c_str()));
            return true;
        }
        if (is("key:")) {
            ci::Input e;
            if (!chord(rest, e)) return false;
            e.kind = ci::InputKind::key_down;
            engine->route_input(e);
            frames(1);
            e.kind = ci::InputKind::key_up;
            engine->route_input(e);
        } else if (is("text:")) {
            ci::Input e;
            e.kind = ci::InputKind::text;
            e.text = rest;
            engine->route_input(e);
        } else if (is("click:")) {
            pointer(ci::InputKind::pointer_move, x, y);
            pointer(ci::InputKind::pointer_down, x, y);
            frames(1);
            pointer(ci::InputKind::pointer_up, x, y);
        } else if (is("double:")) {
            pointer(ci::InputKind::pointer_move, x, y);
            for (const std::uint32_t click : {1u, 2u}) {
                pointer(ci::InputKind::pointer_down, x, y, click);
                frames(1);
                pointer(ci::InputKind::pointer_up, x, y, click);
                frames(1);
            }
        } else if (is("lock:")) {
            auto& lock = engine->shell().client_lock();
            lock = window::ClientLock(600.0, true);   // the engine makes it off
            const double now = 1000.0 + drawn / 60.0;
            lock.relock(rest == "idle" ? window::LockReason::Idle : rest == "sleep" ? window::LockReason::Sleep
                                                                                    : window::LockReason::Launch);
            if (rest == "prompting" || rest == "failed" || rest == "cancelled") {
                const auto attempt = lock.prompt();
                if (rest != "prompting") {
                    (void)lock.answer(attempt, rest == "failed" ? window::LockAnswer::Failed : window::LockAnswer::Cancelled, now);
                }
            }
        } else if (is("attach:")) {
            const auto comma = rest.find(',');
            const fs::path file = files / rest.substr(0, comma);
            fs::create_directories(file.parent_path());
            std::ofstream(file, std::ios::binary) << std::string(std::strtoul(rest.c_str() + comma + 1, nullptr, 10), 'x');
            ci::Input e;
            e.kind = ci::InputKind::paste;
            e.files = {file.string()};
            engine->route_input(e);
        } else if (is("down:")) {
            pointer(ci::InputKind::pointer_down, x, y);
        } else if (is("move:")) {
            pointer(ci::InputKind::pointer_move, x, y);
        } else if (is("up:")) {
            pointer(ci::InputKind::pointer_up, x, y);
        } else if (is("scroll:")) {
            ci::Input e;
            e.kind = ci::InputKind::scroll;
            e.x = x;
            e.y = y;
            e.dy = -dy;   // the window's deltas move the content, v1's the view of it
            engine->route_input(e);
        } else if (s == "as-opened") {   // done when the window opened
        } else if (s == "hide") {
            return step("key:Command+H");
        } else if (s == "lost") {
            link.set_outage(true);
        } else {
            return false;
        }
        frames(4);
        return true;
    }
};

struct Place {
    int left, top, right, bottom;
    std::size_t pixels;
};

// The separate places that differ, largest first, in logical px.
std::vector<Place> places(const std::vector<std::uint8_t>& wrong, std::uint32_t w, std::uint32_t h, int scale) {
    const int cols = static_cast<int>(kWidth) / kTile + 1, rows = static_cast<int>(kHeight) / kTile + 1;
    std::vector<Place> tiles(static_cast<std::size_t>(cols * rows), Place{1 << 20, 1 << 20, -1, -1, 0});
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            if (wrong[static_cast<std::size_t>(y) * w + x] == 0) continue;
            const int lx = static_cast<int>(x) / scale, ly = static_cast<int>(y) / scale;
            auto& t = tiles[static_cast<std::size_t>(ly / kTile * cols + lx / kTile)];
            t = {std::min(t.left, lx), std::min(t.top, ly), std::max(t.right, lx + 1), std::max(t.bottom, ly + 1), t.pixels + 1};
        }
    }
    std::vector<Place> out;
    std::vector<int> queue;
    for (int i = 0; i < cols * rows; ++i) {
        if (tiles[static_cast<std::size_t>(i)].pixels == 0) continue;
        Place sum = tiles[static_cast<std::size_t>(i)];
        tiles[static_cast<std::size_t>(i)].pixels = 0;
        queue.assign(1, i);
        while (!queue.empty()) {
            const int at_tile = queue.back();
            queue.pop_back();
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int cx = at_tile % cols + dx, cy = at_tile / cols + dy;
                    if (cx < 0 || cy < 0 || cx >= cols || cy >= rows) continue;
                    auto& t = tiles[static_cast<std::size_t>(cy * cols + cx)];
                    if (t.pixels == 0) continue;
                    sum = {std::min(sum.left, t.left), std::min(sum.top, t.top), std::max(sum.right, t.right),
                           std::max(sum.bottom, t.bottom), sum.pixels + t.pixels};
                    t.pixels = 0;
                    queue.push_back(cy * cols + cx);
                }
            }
        }
        out.push_back(sum);
    }
    std::sort(out.begin(), out.end(), [](const Place& a, const Place& b) { return a.pixels > b.pixels; });
    return out;
}

// A place that is not v1.0.80's yet, or on purpose, in logical px, and whose it is (not-yet.txt).
struct NotYet {
    float left = 0, top = 0, right = 0, bottom = 0;
    std::string why;
    int scale = 0;               // the one scale it is so at, or 0 for both
    std::size_t differing = 0;   // the pixels in it that are not v1.0.80's, at the scale it is judged at
    int judged_at() const { return scale != 0 ? scale : 1; }
    bool holds(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
};

// The places of `scene`; false when a line of the file cannot be read or names no scene, whichever it is.
bool not_yet(const fs::path& file, const std::string& scene, const std::set<std::string>& scenes, std::vector<NotYet>& out) {
    std::ifstream in(file);
    if (!in.is_open()) {
        std::printf("FAIL: %s is not there\n", file.string().c_str());
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        const auto a = line.find(" | "), b = a == std::string::npos ? a : line.find(" | ", a + 3);
        if (line.empty() || line[0] == '#') continue;
        const auto bad = [&](const std::string& why) {
            std::printf("FAIL: not-yet.txt: %s: %s\n", why.c_str(), line.c_str());
            return false;
        };
        if (b == std::string::npos) return bad("not scene | place | why");
        std::istringstream names(line.substr(0, a));
        bool named = false;
        for (std::string name; names >> name;) {
            if (scenes.count(name) == 0) return bad("no scene " + name);
            named = named || name == scene;
        }
        NotYet place;
        std::string where = line.substr(a + 3, b - a - 3);
        if (where.rfind("1x:", 0) == 0 || where.rfind("2x:", 0) == 0) {
            place.scale = where[0] - '0';
            where = where.substr(3);
        }
        if (std::sscanf(where.c_str(), "%f,%f,%f,%f", &place.left, &place.top, &place.right, &place.bottom) != 4 ||
            place.right <= place.left || place.bottom <= place.top) return bad("no place");
        if (!named) continue;
        place.why = line.substr(b + 3);
        out.push_back(place);
    }
    return in.eof();
}

std::string trimmed(std::string s) {
    const auto a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) return 2;
    const std::string repo = argv[1];
    const fs::path states = argv[2], v1 = argv[3], out = argv[4];
    std::set<std::string> only(argv + 5, argv + argc);
    const bool witness = only.erase("--witness") != 0, stale = only.erase("--witness-stale") != 0;
    std::vector<int> scales{1, 2};
    if (only.erase("--1x") != 0) scales = {1};
    if (only.erase("--2x") != 0) scales = {2};
    std::string line;
    std::set<std::string> known;
    {
        std::ifstream names(fs::path(repo) / "tools/window-reference/scenes.txt");
        while (std::getline(names, line)) {
            if (!line.empty() && line[0] != '#') known.insert(line.substr(0, line.find_first_of(" |")));
        }
    }
    std::ifstream scenes(fs::path(repo) / "tools/window-reference/scenes.txt");
    int drawn = 0, same = 0, failed = 0;
    while (std::getline(scenes, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> parts;
        for (std::size_t from = 0;;) {
            const auto bar = line.find(" | ", from);
            parts.push_back(parts.size() < 2 ? trimmed(line.substr(from, bar - from)) : line.substr(from, bar - from));
            if (bar == std::string::npos) break;
            from = bar + 3;
        }
        if (parts.size() < 2 || (!only.empty() && only.count(parts[0]) == 0)) continue;
        jl::JsonValue facts;
        std::string error;
        if (!jl::parse_json(read_file(states / (parts[1] + ".json")), facts, error)) {
            std::printf("FAIL: %s: no facts: %s\n", parts[0].c_str(), error.c_str());
            ++failed;
            continue;
        }
        std::vector<NotYet> excepted;
        if (!not_yet(fs::path(repo) / "tools/window-reference/not-yet.txt", parts[0], known, excepted)) ++failed;
        if (stale) excepted.push_back(NotYet{0, 0, 1000, 55, "the witness", 0, 0});
        for (const int scale : scales) {
            ++drawn;
            const std::string what = parts[0] + "\t" + std::to_string(scale) + "x\t";
            Window w;
            w.files = out / parts[0] / "pasted";
            if (!w.open(repo, facts, static_cast<float>(scale), std::count(parts.begin(), parts.end(), "as-opened") != 0)) {
                std::printf("FAIL: %sthe window did not open\n", what.c_str());
                ++failed;
                continue;
            }
            if (witness) (void)w.engine->shell().select_tab(w.engine->shell().tab_strip().tabs().back().tab_id, g_time);
            w.frames(4);
            bool stepped = true;
            for (std::size_t i = 2; i < parts.size() && stepped; ++i) stepped = w.step(parts[i]);
            std::error_code gone;
            fs::remove_all(w.files, gone);
            if (w.broken) {
                ++failed;
                std::printf("FAIL: %s at %dx: v2's window was not drawn by Prax, so nothing of it can be judged\n", parts[0].c_str(), scale);
            }
            Picture want;
            if (!stepped || !test::read_png(read_file(v1 / parts[0] / (std::to_string(scale) + "x.png")), want) ||
                want.rgba.size() != w.picture.rgba.size()) {
                std::printf("FAIL: %s%s\n", what.c_str(), stepped ? "v1's picture is not there, or of another size" : "a step could not be done");
                ++failed;
                continue;
            }
            test::write_png(w.picture, (out / parts[0] / (std::to_string(scale) + "x.png")).string());
            std::size_t differing = 0, far = 0, held = 0, held_differing = 0;
            int worst = 0;
            std::vector<std::uint8_t> wrong(static_cast<std::size_t>(want.w) * want.h), unnamed(wrong.size());
            for (std::size_t i = 0; i < wrong.size(); ++i) {
                int d = 0;
                for (std::size_t c = 0; c < 4; ++c) d = std::max(d, std::abs(int(want.rgba[i * 4 + c]) - int(w.picture.rgba[i * 4 + c])));
                worst = std::max(worst, d);
                differing += d > 0 ? 1 : 0;
                far += d > 8 ? 1 : 0;
                wrong[i] = d > 0 ? 1 : 0;
                const float x = (static_cast<float>(i % want.w) + 0.5f) / static_cast<float>(scale);
                const float y = (static_cast<float>(i / want.w) + 0.5f) / static_cast<float>(scale);
                bool not_held = false;
                for (auto& place : excepted) {
                    if ((place.scale != 0 && place.scale != scale) || !place.holds(x, y)) continue;
                    not_held = true;
                    place.differing += scale == place.judged_at() && d > kRounding ? 1 : 0;
                }
                if (not_held) continue;
                ++held;
                held_differing += d > kRounding ? 1 : 0;
                unnamed[i] = d > kRounding ? 1 : 0;
            }
            const auto say_places = [](const std::vector<Place>& found, std::size_t most) {
                for (std::size_t i = 0; i < found.size() && i < most; ++i) {
                    std::printf("%s%d,%d,%d,%d(%zu)", i == 0 ? "" : " ", found[i].left, found[i].top, found[i].right,
                                found[i].bottom, found[i].pixels);
                }
                if (found.size() > most) std::printf(" and %zu more", found.size() - most);
            };
            if (held_differing != 0) {
                ++failed;
                std::printf("FAIL: %s at %dx is not v1.0.80's: %zu pixels of the %zu held to it differ, at ", parts[0].c_str(),
                            scale, held_differing, held);
                say_places(places(unnamed, want.w, want.h, scale), 20);
                std::printf("\n");
            }
            if (differing == 0) ++same;
            std::printf("%s%zu\t%zu\t%d\t", what.c_str(), differing, far, worst);
            const auto found = places(wrong, want.w, want.h, scale);
            say_places(found, 8);
            // Nothing held: a pass says nothing of it.
            std::printf("%s\n", differing == 0 ? "the same" : held == 0 ? "\tnothing is held" : "");
            std::fflush(stdout);
        }
        for (const auto& place : excepted) {
            if (place.differing != 0 || std::count(scales.begin(), scales.end(), place.judged_at()) == 0) continue;
            ++failed;
            std::printf("FAIL: %s: %g,%g,%g,%g is v1.0.80's by now at %dx, so take it from not-yet.txt%s: %s\n", parts[0].c_str(),
                        place.left, place.top, place.right, place.bottom, place.judged_at(),
                        place.scale == 0 ? " (or name it 2x: if it still differs there)" : "", place.why.c_str());
        }
    }
    std::printf("%d of %d pictures are v1.0.80's, to the pixel\n", same, drawn);
    std::fflush(stdout);
    if (drawn == 0) std::fprintf(stderr, "referee: no such scene\n");
    return failed != 0 || drawn == 0 ? 1 : 0;
}
