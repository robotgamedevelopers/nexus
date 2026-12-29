// The board's MCP verbs end to end, as an AI calls them: JSON-RPC tools/call nexus_bus_status into McpServer, bound to
// a server-made CallerContext (the mock identity), through handle_board and BusBoardHost into the A9 BusEngine over the
// engine's own A2StoreBusBackend and a real A2 store on disk, files in and out of per-AI work directories.
// v1 behaviour (main: src/server/drivers.cpp notesQuery, src/sync/notes.cpp): board lists the newest 20 open notes in
// Shared / For you / Private; board all; board post (shared, to an AI, to self, with files up to 10 MB each); board
// read; board save (never over a file; optional name); board take (exactly one taker wins).
#include "app/broker/board_bus_host.h"
#include "app/broker/bus_timer_port.h"
#include "app/broker/mcp_server.h"
#include "app/engine/engine.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace store = nexus::app::store;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line, const std::string& detail = {}) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s%s%s\n", line, expr, detail.empty() ? "" : "\n  got: ", detail.c_str());
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)
void check_has(const std::string& text, const std::string& needle, bool want, int line) {
    const std::string what = (want ? "contains: " : "lacks: ") + needle;
    check((text.find(needle) != std::string::npos) == want, what.c_str(), line, text);
}
#define CHECK_IN(text, needle) check_has((text), (needle), true, __LINE__)
#define CHECK_OUT(text, needle) check_has((text), (needle), false, __LINE__)

void write_file(const fs::path& p, const std::string& bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string read_file(const fs::path& p) {
    std::ifstream i(p, std::ios::binary);
    std::stringstream ss;
    ss << i.rdbuf();
    return ss.str();
}

struct Answer {
    bool ok = false;
    std::string text;
    std::string raw;
};

// One world: a store on disk, the bus over the engine's A2 backend, the board host, and the broker.
struct World {
    fs::path root;
    std::unique_ptr<store::Fs> osfs;
    std::unique_ptr<store::Store> st;
    std::unique_ptr<engine::A2StoreBusBackend> backend;
    bus::ManualClock clock{1796000000000ULL};
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    std::unique_ptr<bus::BusEngine> eng;
    std::unique_ptr<broker::BusBoardHost> host;
    std::unique_ptr<broker::McpServer> server;
    std::atomic<int> next_id{1};

    explicit World(const fs::path& r, bool fresh, const broker::PolicyEvaluator* hook = nullptr) : root(r) {
        std::error_code ec;
        if (fresh) fs::remove_all(root, ec);
        fs::create_directories(root / "store", ec);
        osfs = store::make_os_fs();
        store::OpenOptions opts;
        opts.create_if_missing = true;
        CHECK(store::Store::open(*osfs, (root / "store").string(), opts, st).is_ok());
        backend = std::make_unique<engine::A2StoreBusBackend>(*st);
        eng = std::make_unique<bus::BusEngine>(*backend, clock, scanner, sink);
        if (fresh) {
            CHECK(eng->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
            for (const char* ai : {"emma", "rowan", "stella", "aurora", "johnny", "patrick", "fable", "muse"})
                CHECK(eng->add_ai(ai).ok);
        }
        host = std::make_unique<broker::BusBoardHost>(*eng, *st, [r = root](const broker::CallerContext& c) {
            return (r / "tmp" / c.ai_name).string();
        });
        broker::BrokerConfig cfg;
        cfg.directory.owner = "glenn";
        cfg.directory.enable_host_nova_bridge = false;
        cfg.directory.ai_work_root_base = (root / "work").string();
        cfg.directory.resolve_harness_temp_dirs = [r = root](const broker::CallerContext& c) {
            return std::vector<std::string>{(r / "harness" / c.ai_name / "tmp").string()};
        };
        cfg.starlark_hook = hook;
        cfg.board_host = host.get();
        server = std::make_unique<broker::McpServer>(std::move(cfg));
        for (const char* ai : {"emma", "rowan", "stella", "aurora", "johnny", "patrick", "fable", "muse"}) {
            fs::create_directories(root / "work" / ai, ec);
            fs::create_directories(root / "tmp" / ai, ec);
        }
    }

    ~World() {
        server.reset();
        host.reset();
        eng.reset();
        backend.reset();
        if (st) (void)st->close();
    }

    static broker::CallerContext caller(const std::string& ai) {
        broker::CallerContext c;
        c.ai_name = ai;
        c.owner = "glenn";
        c.workspace_org = "robotgamedevelopers";
        c.session_id = "s-" + ai;
        return c;
    }

    Answer call(const std::string& ai, const std::string& args_json) {
        const std::string req = R"({"jsonrpc":"2.0","id":)" + std::to_string(next_id++) +
                                R"(,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":)" + args_json +
                                "}}";
        Answer a;
        a.raw = server->handle_json(caller(ai), req);
        broker::JsonValue v;
        std::string why;
        if (!broker::parse_json(a.raw, v, why)) return a;
        const broker::JsonValue* res = v.find("result");
        if (res == nullptr) {
            const broker::JsonValue* err = v.find("error");
            if (err != nullptr) err->get_string("message", a.text);
            return a;
        }
        bool is_error = true;
        res->get_bool("isError", is_error);
        const broker::JsonValue* content = res->find("content");
        if (content != nullptr && content->is_array() && !content->array_val.empty())
            content->array_val[0].get_string("text", a.text);
        a.ok = !is_error;
        return a;
    }

    fs::path work(const std::string& ai) const { return root / "work" / ai; }
};

std::string json_str(const std::string& s) {
    broker::JsonValue v = broker::JsonValue::make_string(s);
    return broker::dump_json(v);
}

// "Posted nb-...-N on ..." -> the id.
std::string posted_id(const std::string& text) {
    const std::size_t at = text.find("nb-");
    if (at == std::string::npos) return {};
    const std::size_t end = text.find(' ', at);
    return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

std::size_t count_of(const std::string& hay, const std::string& needle) {
    std::size_t n = 0;
    for (std::size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + needle.size())) ++n;
    return n;
}

// The section of a board text: from its title to the next blank line.
std::string section(const std::string& board, const std::string& title) {
    const std::size_t at = board.find(title + "\n");
    if (at == std::string::npos) return {};
    const std::size_t end = board.find("\n\n", at);
    return board.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

void test_board_and_timer_discovery() {
    World w(fs::current_path() / "combined-status", true);
    broker::BusTimerPort timers(*w.eng);
    for (bool bridge : {false, true}) {
        broker::BrokerConfig cfg;
        cfg.directory.owner = "glenn";
        cfg.directory.enable_host_nova_bridge = bridge;
        cfg.board_host = w.host.get();
        cfg.timer_port = &timers;
        w.server = std::make_unique<broker::McpServer>(std::move(cfg));
        int count = 0;
        for (const auto& tool : w.server->tools()) {
            if (tool.name != "nexus_bus_status") continue;
            ++count;
            const auto schema = broker::dump_json(tool.input_schema);
            CHECK_IN(schema, "board post");
            CHECK_IN(schema, "attach");
            CHECK_IN(schema, "scheduled");
            CHECK_IN(schema, "cancel");
            CHECK((schema.find("pending") != std::string::npos) == bridge);
        }
        CHECK(count == 1);
        CHECK(w.call("emma", R"({"action":"board"})").ok);
        const auto scheduled = w.call("emma", R"({"action":"scheduled"})");
        CHECK(scheduled.ok);
        CHECK_IN(scheduled.text, "No timed messages pending.");
    }
    w.server.reset();
}

void test_tool_listed() {
    World w(fs::current_path() / "listed", true);
    const std::string resp = w.server->handle_json(World::caller("emma"),
                                                   R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    CHECK_IN(resp, "nexus_bus_status");
    CHECK_IN(resp, "board take");
    CHECK_IN(resp, "exactly one taker wins");
}

void test_post_read_list_save_take() {
    World w(fs::current_path() / "flow", true);
    write_file(w.work("emma") / "patch.diff", "diff --git a/x b/x\n+one line\n");
    write_file(w.root / "tmp" / "emma" / "log.txt", std::string("build log\n") + std::string(3000, 'x'));

    // Shared, with a file from the work directory (relative) and one from the AI's own temporary directory.
    const Answer shared = w.call("emma", R"({"action":"board post","text":"Who takes the build?\nDetails below.","attach":["patch.diff",)" +
                                             json_str((w.root / "tmp" / "emma" / "log.txt").string()) + "]}");
    CHECK(shared.ok);
    CHECK_IN(shared.text, " on the shared board, with 2 file(s).");
    const std::string sid = posted_id(shared.text);
    CHECK(!sid.empty());
    // The file is kept in the A2 store, beside the note, as the migration keeps v1's.
    store::Record rec;
    CHECK(w.st->get_into("bus.board_attachment", sid + "/patch.diff", rec));

    // To an AI (with the nexus/ prefix), and to self.
    const Answer directed = w.call("emma", R"({"action":"board post","text":"For rowan only","to":"nexus/rowan"})");
    CHECK(directed.ok);
    CHECK_IN(directed.text, " on rowan's part of the board.");
    const Answer priv = w.call("emma", R"({"action":"board post","text":"emma's own reminder","to":"emma"})");
    CHECK(priv.ok);
    CHECK_IN(priv.text, " on your private board.");
    const std::string did = posted_id(directed.text), pid = posted_id(priv.text);

    const Answer unknown = w.call("emma", R"({"action":"board post","text":"x","to":"nobody"})");
    CHECK(!unknown.ok);
    CHECK_IN(unknown.text, "nobody is not one.");
    const Answer blank = w.call("emma", R"({"action":"board post","text":"   "})");
    CHECK(!blank.ok);
    CHECK_IN(blank.text, "A note needs text.");

    // Each AI's board: three sections, each note only where it belongs.
    const Answer rb = w.call("rowan", R"({"action":"board"})");
    CHECK(rb.ok);
    CHECK_IN(section(rb.text, "Shared"), sid + "  ");
    CHECK_IN(section(rb.text, "Shared"), "from emma  [2 files]  Who takes the build?");
    CHECK_OUT(section(rb.text, "Shared"), "Details below.");
    CHECK_IN(section(rb.text, "For you"), did);
    CHECK_IN(section(rb.text, "Private"), "(none)");
    CHECK_OUT(rb.text, pid);
    const Answer sb = w.call("stella", R"({"action":"board"})");
    CHECK_IN(sb.text, sid);
    CHECK_OUT(sb.text, did);
    CHECK_OUT(sb.text, pid);
    CHECK_IN(section(sb.text, "For you"), "(none)");
    const Answer eb = w.call("emma", R"({"action":"board"})");
    CHECK_IN(section(eb.text, "Private"), pid);
    CHECK_IN(section(eb.text, "Posted by you for others"), did + "  ");
    CHECK_IN(section(eb.text, "Posted by you for others"), " to rowan");

    // Read: v1's text; another AI's directed note is not on stella's board.
    const Answer rd = w.call("stella", R"({"action":"board read","id":")" + sid + R"("})");
    CHECK(rd.ok);
    CHECK_IN(rd.text, sid + " from emma on the shared board, posted ");
    CHECK_IN(rd.text, "Who takes the build?\nDetails below.");
    CHECK_IN(rd.text, "Files (board save " + sid + " [<name>] copies them into your work directory):");
    CHECK_IN(rd.text, "  patch.diff  ");
    const Answer hidden = w.call("stella", R"({"action":"board read","id":")" + did + R"("})");
    CHECK(!hidden.ok);
    CHECK_IN(hidden.text, "No note " + did + " on your board");

    // Save: every file into the work directory, byte for byte; never over one.
    const Answer sv = w.call("rowan", R"({"action":"board save","id":")" + sid + R"("})");
    CHECK(sv.ok);
    CHECK_IN(sv.text, "Saved (2 file(s) copied into ");
    CHECK(read_file(w.work("rowan") / "patch.diff") == read_file(w.work("emma") / "patch.diff"));
    CHECK(read_file(w.work("rowan") / "log.txt") == read_file(w.root / "tmp" / "emma" / "log.txt"));
    write_file(w.work("stella") / "log.txt", "stella's own log");
    const Answer over = w.call("stella", R"({"action":"board save","id":")" + sid + R"("})");
    CHECK(!over.ok);
    CHECK_IN(over.text, "log.txt is already in your work directory; nothing was copied.");
    CHECK(!fs::exists(w.work("stella") / "patch.diff"));
    CHECK(read_file(w.work("stella") / "log.txt") == "stella's own log");
    // name: that file alone.
    const Answer one = w.call("stella", R"({"action":"board save","id":")" + sid + R"(","name":"patch.diff"})");
    CHECK(one.ok);
    CHECK_IN(one.text, "Saved (1 file(s) copied into ");
    CHECK(fs::exists(w.work("stella") / "patch.diff"));
    CHECK(read_file(w.work("stella") / "log.txt") == "stella's own log");
    const Answer noname = w.call("stella", R"({"action":"board save","id":")" + sid + R"(","name":"other.txt"})");
    CHECK(!noname.ok);
    CHECK_IN(noname.text, "carries no file named other.txt.");
    const Answer pathname = w.call("stella", R"({"action":"board save","id":")" + sid + R"(","name":"a/b"})");
    CHECK(!pathname.ok);

    // Take: refused, and the note left on, when a file's name is taken in the taker's work directory.
    const Answer blocked = w.call("stella", R"({"action":"board take","id":")" + sid + R"("})");
    CHECK(!blocked.ok);
    CHECK_IN(blocked.text, "already in your work directory");
    CHECK_IN(w.call("stella", R"({"action":"board"})").text, sid);
    // A take with free names: the files come along, the note goes off, its files leave the store.
    const Answer took = w.call("aurora", R"({"action":"board take","id":")" + sid + R"("})");
    CHECK(took.ok);
    CHECK_IN(took.text, "Took " + sid + " off the board (2 file(s) copied into ");
    CHECK(fs::exists(w.work("aurora") / "patch.diff"));
    CHECK(!w.st->get_into("bus.board_attachment", sid + "/patch.diff", rec));
    const Answer late = w.call("rowan", R"({"action":"board take","id":")" + sid + R"("})");
    CHECK(!late.ok);
    CHECK_IN(late.text, sid + " was already taken by aurora at ");
    CHECK_OUT(w.call("rowan", R"({"action":"board"})").text, sid);
    const Answer all = w.call("rowan", R"({"action":"board all"})");
    CHECK_IN(all.text, sid);
    CHECK_IN(all.text, "taken by aurora at ");
    const Answer readtaken = w.call("rowan", R"({"action":"board read","id":")" + sid + R"("})");
    CHECK(!readtaken.ok);
    CHECK_IN(readtaken.text, "was already taken by aurora");

    // A directed note: its recipient takes it; no one else sees it to take.
    CHECK(!w.call("stella", R"({"action":"board take","id":")" + did + R"("})").ok);
    const Answer dt = w.call("rowan", R"({"action":"board take","id":")" + did + R"("})");
    CHECK(dt.ok);
    CHECK_IN(dt.text, "Took " + did + " off the board.");
}

void test_newest_twenty_across_sections() {
    World w(fs::current_path() / "twenty", true);
    for (int i = 0; i < 25; ++i) {
        w.clock.advance(1000);
        CHECK(w.call("stella", R"({"action":"board post","text":"shared task )" + std::to_string(i) + R"("})").ok);
    }
    w.clock.advance(1000);
    const Answer newest = w.call("emma", R"({"action":"board post","text":"newest, for rowan","to":"rowan"})");
    CHECK(newest.ok);
    const Answer b = w.call("rowan", R"({"action":"board"})");
    // The newest 20 open notes of all of rowan's board, not the first 20 of the Shared section: the note for rowan is
    // the newest of all and is shown; 26 open, 20 shown, 6 more.
    CHECK_IN(section(b.text, "For you"), posted_id(newest.text));
    CHECK(count_of(b.text, "\nnb-") == 20);
    CHECK_IN(b.text, "shared task 24");
    CHECK_OUT(b.text, "shared task 5\n");
    CHECK_IN(b.text, "6 more open notes not shown; board all lists every note, the taken ones too.");
    const Answer all = w.call("rowan", R"({"action":"board all"})");
    CHECK(count_of(all.text, "\nnb-") == 26);
}

// Notes posted in one millisecond list in posting order, newest first: nb-...-12 above nb-...-2 (the bus alone orders
// them by id as text).
void test_same_millisecond_order() {
    World w(fs::current_path() / "samems", true);
    std::vector<std::string> ids;
    for (int i = 1; i <= 12; ++i) {
        const Answer a = w.call("emma", R"({"action":"board post","text":"same ms )" + std::to_string(i) + R"("})");
        ids.push_back(posted_id(a.text));
    }
    const std::string b = w.call("rowan", R"({"action":"board"})").text;
    std::size_t last = 0;
    bool ordered = true;
    for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
        const std::size_t at = b.find("\n" + *it + "  ");
        if (at == std::string::npos || at < last) ordered = false;
        last = at;
    }
    check(ordered, "newest first within one millisecond", __LINE__, b);
}

void test_v1_argument_words() {
    World w(fs::current_path() / "argwords", true);
    CHECK_IN(w.call("emma", R"({"action":"board read"})").text, "Give the id with board read.");
    CHECK_IN(w.call("emma", R"({"action":"board","id":"nb-1"})").text, "board takes no id.");
    CHECK_IN(w.call("emma", R"({"action":"board take","id":"nb-x1"})").text, "Give an id as scheduled or board lists it");
    CHECK_IN(w.call("emma", R"({"action":"board post"})").text, "Give the note's text.");
    const Answer empty_recipient = w.call("emma", R"({"action":"board post","text":"t","to":""})");
    CHECK(!empty_recipient.ok);
    CHECK_IN(w.call("emma", R"({"action":"board all","text":"x"})").text, "board all takes no text.");
    CHECK_IN(w.call("emma", R"({"action":"board","to":"rowan"})").text, "Only board post takes to and attach.");
    CHECK_IN(w.call("emma", R"({"action":"board take","id":"nb-1","name":"x"})").text, "Only board save takes name.");
    CHECK_IN(w.call("emma", R"({"action":"board","taking":"open"})").text, "board takes no taking, on or off.");
    CHECK_IN(w.call("emma", R"({"action":"board post","text":"t","attach":["./x.txt"]})").text,
             "./x.txt is outside your work directory");
    CHECK_IN(w.call("emma", R"({"action":"board post","text":"t","attach":["missing.txt"]})").text,
             "missing.txt: no such file.");
}

void test_files_stay_inside_and_small() {
    World w(fs::current_path() / "files", true);
    write_file(w.root / "outside" / "secret.txt", "not yours");
    const Answer out = w.call("emma", R"({"action":"board post","text":"x","attach":[)" +
                                         json_str((w.root / "outside" / "secret.txt").string()) + "]}");
    CHECK(!out.ok);
    CHECK_IN(out.text, "is outside your work directory and your own temporary directory");
    const Answer other = w.call("emma", R"({"action":"board post","text":"x","attach":[)" +
                                           json_str((w.work("rowan") / "patch.diff").string()) + "]}");
    CHECK(!other.ok);
    const Answer dotdot = w.call("emma", R"({"action":"board post","text":"x","attach":["../rowan/patch.diff"]})");
    CHECK(!dotdot.ok);
#if !defined(_WIN32)
    std::error_code ec;
    fs::create_symlink(w.root / "outside" / "secret.txt", w.work("emma") / "link.txt", ec);
    CHECK(!ec);
    const Answer link = w.call("emma", R"({"action":"board post","text":"x","attach":["link.txt"]})");
    CHECK(!link.ok);
    CHECK_IN(link.text, "is outside your work directory");
#endif
    const fs::path fenced = w.work("emma") / "vault" / "synthetic.bin";
    write_file(fenced, {});
    fs::resize_file(fenced, 10u * 1024u * 1024u + 1u);
    const Answer protected_path = w.call("emma", R"({"action":"board post","text":"x","attach":["vault/synthetic.bin"]})");
    CHECK(!protected_path.ok);
    CHECK_IN(protected_path.text, "is outside your work directory");
    write_file(w.work("emma") / "big.bin", std::string(10u * 1024u * 1024u + 1u, 'b'));
    const Answer big = w.call("emma", R"({"action":"board post","text":"x","attach":["big.bin"]})");
    CHECK(!big.ok);
    CHECK_IN(big.text, "is over 10 MB, the most one attached file may be.");
    write_file(w.work("emma") / "max.bin", std::string(10u * 1024u * 1024u, 'm'));
    const Answer maxed = w.call("emma", R"({"action":"board post","text":"ten megabytes","attach":["max.bin"]})");
    CHECK(maxed.ok);
    write_file(w.work("emma") / "sub" / "max.bin", "same name");
    const Answer twice = w.call("emma", R"({"action":"board post","text":"x","attach":["max.bin","sub/max.bin"]})");
    CHECK(!twice.ok);
    CHECK_IN(twice.text, "Two files are named max.bin");
    const Answer missing = w.call("emma", R"({"action":"board post","text":"x","attach":["nope.txt"]})");
    CHECK(!missing.ok);
    // Refused posts leave nothing: only the 10 MB note is on the board, and no staged file is left in the store.
    const Answer b = w.call("emma", R"({"action":"board all"})");
    CHECK(count_of(b.text, "\nnb-") == 1);
    CHECK(w.st->list("bus.board_attachment").size() == 1);
    // The temporary directory her harness gives its shell is hers too, and never another AI's.
    std::error_code made;
    fs::create_directories(w.root / "harness" / "emma" / "tmp", made);
    fs::create_directories(w.root / "harness" / "rowan" / "tmp", made);
    write_file(w.root / "harness" / "emma" / "tmp" / "shot.txt", "hers");
    write_file(w.root / "harness" / "rowan" / "tmp" / "shot.txt", "his");
    const auto attach = [&](const char* of) {
        return w.call("emma", R"({"action":"board post","text":"x","attach":[)" +
                                  json_str((w.root / "harness" / of / "tmp" / "shot.txt").string()) + "]}");
    };
    CHECK(attach("emma").ok);
    const Answer his = attach("rowan");
    CHECK(!his.ok);
    CHECK_IN(his.text, "is outside your work directory");
}

void test_identity_is_bound() {
    World w(fs::current_path() / "identity", true);
    // An identity field in the call is refused outright: the caller is the bound session.
    const Answer as = w.call("stella", R"({"action":"board post","text":"x","as":"emma"})");
    CHECK(!as.ok);
    CHECK_IN(as.text, "caller identity");
    const Answer from = w.call("stella", R"({"action":"board post","text":"x","from":"emma","to":"emma"})");
    CHECK(!from.ok);
    // A verb's unknown argument is refused, never ignored.
    const Answer extra = w.call("stella", R"({"action":"board","text":"x"})");
    CHECK(!extra.ok);
    // And the author is the bound caller.
    const Answer p = w.call("stella", R"({"action":"board post","text":"by stella"})");
    CHECK(p.ok);
    CHECK_IN(w.call("emma", R"({"action":"board"})").text, "from stella  by stella");
}

void test_board_applies_policy_before_posting() {
    struct ReadOnlyBoard final : broker::PolicyEvaluator {
        broker::PolicyDecision evaluate(const broker::PolicyQuery& query) const override {
            broker::PolicyDecision decision;
            decision.allowed = !query.writes;
            decision.reason = "fixture denies board writes";
            return decision;
        }
    } hook;
    World w(fs::current_path() / "policy", true, &hook);
    const Answer post = w.call("emma", R"({"action":"board post","text":"policy refused note"})");
    CHECK(!post.ok);
    CHECK_IN(post.text, "fixture denies board writes");
    const Answer list = w.call("emma", R"({"action":"board"})");
    CHECK(list.ok);
    CHECK_OUT(list.text, "policy refused note");
}

void test_exactly_one_taker() {
    World w(fs::current_path() / "race", true);
    write_file(w.work("emma") / "claim.txt", "the task");
    const Answer p = w.call("emma", R"({"action":"board post","text":"claim me","attach":["claim.txt"]})");
    CHECK(p.ok);
    const std::string id = posted_id(p.text);
    const std::vector<std::string> takers = {"rowan", "stella", "aurora", "johnny", "patrick", "fable", "muse"};
    std::vector<Answer> got(takers.size());
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < takers.size(); ++i)
        threads.emplace_back([&, i] { got[i] = w.call(takers[i], R"({"action":"board take","id":")" + id + R"("})"); });
    for (auto& t : threads) t.join();
    int wins = 0, lost = 0, files = 0;
    std::string winner;
    for (std::size_t i = 0; i < takers.size(); ++i) {
        if (got[i].ok) {
            ++wins;
            winner = takers[i];
        } else if (got[i].text.find("was already taken by") != std::string::npos) {
            ++lost;
        }
        if (fs::exists(w.work(takers[i]) / "claim.txt")) ++files;
    }
    CHECK(wins == 1);
    CHECK(lost == static_cast<int>(takers.size()) - 1);
    CHECK(files == 1);  // only the winner's work directory has the file: a loser has nothing written
    CHECK(!winner.empty() && read_file(w.work(winner) / "claim.txt") == "the task");
    CHECK(w.st->list("bus.board_attachment").empty());
}

// Negative control for the race check above: with the bus's test-only non-atomic take (BusFault::DoubleTake) two
// takers both "win", and the end-to-end check sees it. So the single-winner result above is the bus's CAS, through
// the MCP surface, and not an accident of the test.
void test_double_take_fault_is_seen() {
    World w(fs::current_path() / "double", true);
    const Answer p = w.call("emma", R"({"action":"board post","text":"claim me"})");
    const std::string id = posted_id(p.text);
    w.eng->set_fault_for_test(bus::BusFault::DoubleTake);
    const bool a = w.call("rowan", R"({"action":"board take","id":")" + id + R"("})").ok;
    w.eng->set_fault_for_test(bus::BusFault::DoubleTake);
    const bool b = w.call("stella", R"({"action":"board take","id":")" + id + R"("})").ok;
    w.eng->set_fault_for_test(bus::BusFault::None);
    // Two "Took" answers: what the race test would count as wins == 2 and fail on.
    CHECK(a && b);
}

// The board outlives the server: notes and their files are read back after the store is closed and opened again.
void test_durable_across_reopen() {
    const fs::path root = fs::current_path() / "durable";
    std::string id;
    {
        World w(root, true);
        write_file(w.work("emma") / "keep.txt", "kept bytes");
        const Answer p = w.call("emma", R"({"action":"board post","text":"durable","attach":["keep.txt"]})");
        CHECK(p.ok);
        id = posted_id(p.text);
    }
    World again(root, false);
    const Answer rd = again.call("rowan", R"({"action":"board read","id":")" + id + R"("})");
    CHECK(rd.ok);
    CHECK_IN(rd.text, "durable");
    const Answer sv = again.call("rowan", R"({"action":"board save","id":")" + id + R"("})");
    CHECK(sv.ok);
    CHECK(read_file(again.work("rowan") / "keep.txt") == "kept bytes");
}

// Row 3.8 BUS-2: a note and its files are one store commit. When that commit is refused, nothing is posted, the answer
// says so, and the board and the store hold neither the note nor any file (before, the note committed first and a
// failed file move left it on the board with files nobody could read). The store is an A2 store on MemFs.
void test_refused_post_leaves_nothing() {
    store::MemFs mfs;
    CHECK(mfs.make_dir("/board-refused").is_ok());
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(mfs, "/board-refused", store::OpenOptions{}, st).is_ok() && st != nullptr);
    if (st == nullptr) return;
    engine::A2StoreBusBackend backend(*st);
    bus::ManualClock clock{1796000000000ULL};
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BusEngine b(backend, clock, scanner, sink);
    CHECK(b.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
    CHECK(b.add_ai("emma").ok);
    broker::BusBoardHost host(b, *st);
    mfs.fail_next_write(1000);
    std::string id, why;
    CHECK(!host.post("emma", "", "with a file", {broker::BoardUpload{"a.txt", "bytes"}}, id, why));
    CHECK(id.empty());
    CHECK_IN(why, "Nothing was posted");
    bus::BusState state;
    CHECK(b.snapshot_checked(state).ok);
    CHECK(state.board.empty());
    CHECK(st->list("bus.board_attachment").empty());
}

// An uncertain commit (the batch reached the log, its final directory sync failed) may be durable: the poster is told
// it is not known whether the note was posted, never that nothing was posted, so it does not post it twice.
void test_uncertain_post_is_not_told_nothing() {
    class DirSyncFaultFs final : public store::MemFs {
    public:
        bool fail_dir_sync = false;
        store::Status sync_dir(const std::string& dir) override {
            if (fail_dir_sync) return store::Status::failed("injected directory sync failure");
            return store::MemFs::sync_dir(dir);
        }
    };
    DirSyncFaultFs mfs;
    CHECK(mfs.make_dir("/board-uncertain").is_ok());
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(mfs, "/board-uncertain", store::OpenOptions{}, st).is_ok() && st != nullptr);
    if (st == nullptr) return;
    engine::A2StoreBusBackend backend(*st);
    bus::ManualClock clock{1796000000000ULL};
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BusEngine b(backend, clock, scanner, sink);
    CHECK(b.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
    CHECK(b.add_ai("emma").ok);
    broker::BusBoardHost host(b, *st);
    mfs.fail_dir_sync = true;
    std::string id, why;
    CHECK(!host.post("emma", "", "with a file", {broker::BoardUpload{"a.txt", "bytes"}}, id, why));
    CHECK_IN(why, "It is not known whether the note was posted");
    CHECK_OUT(why, "Nothing was posted");
}

// A host whose bus is not kept in its own store cannot put a note's files in the note's commit, so it refuses a post
// with files rather than commit them apart (a note without files, or files without a note).
void test_files_need_the_bus_in_the_same_store() {
    store::MemFs mfs;
    CHECK(mfs.make_dir("/board-apart").is_ok());
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(mfs, "/board-apart", store::OpenOptions{}, st).is_ok() && st != nullptr);
    if (st == nullptr) return;
    bus::MemoryStoreBackend elsewhere;
    bus::ManualClock clock{1796000000000ULL};
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BusEngine b(elsewhere, clock, scanner, sink);
    CHECK(b.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
    CHECK(b.add_ai("emma").ok);
    broker::BusBoardHost host(b, *st);
    std::string id, why;
    CHECK(!host.post("emma", "", "with a file", {broker::BoardUpload{"a.txt", "bytes"}}, id, why));
    CHECK_IN(why, "Nothing was posted");
    CHECK(b.snapshot().board.empty());
    CHECK(st->list("bus.board_attachment").empty());
    CHECK(host.post("emma", "", "no files", {}, id, why));
    CHECK(b.snapshot().board.size() == 1);
}

}  // namespace

int main() {
    test_tool_listed();
    test_board_and_timer_discovery();
    test_post_read_list_save_take();
    test_newest_twenty_across_sections();
    test_same_millisecond_order();
    test_v1_argument_words();
    test_files_stay_inside_and_small();
    test_identity_is_bound();
    test_board_applies_policy_before_posting();
    test_exactly_one_taker();
    test_double_take_fault_is_seen();
    test_durable_across_reopen();
    test_refused_post_leaves_nothing();
    test_files_need_the_bus_in_the_same_store();
    test_uncertain_post_is_not_told_nothing();
    std::printf("app_engine_board_mcp_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
