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
#include "app/store/schema.h"
#include "core/crypto/pq_sign.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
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

// The largest block asked for since it was last set to 0 (operator new, below).
std::atomic<std::size_t> g_largest{0};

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
        bus::BusOptions bus_opts;
        bus_opts.strict_quarantine = false;  // as the engine has it
        eng = std::make_unique<bus::BusEngine>(*backend, clock, scanner, sink, bus_opts);
        if (fresh) {
            CHECK(eng->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
            for (const char* ai : {"emma", "rowan", "stella", "aurora", "johnny", "patrick", "fable", "muse"})
                CHECK(eng->add_ai(ai).ok);
        }
        host = std::make_unique<broker::BusBoardHost>(*eng, *st, [r = root](const broker::CallerContext& c) {
            return (r / "tmp" / c.ai_name).string();
        });
        std::string why;
        CHECK(host->open_files(files_dir().string(), why));
        CHECK(why.empty());
        broker::BrokerConfig cfg;
        cfg.directory.owner = "glenn";
        cfg.directory.enable_host_nova_bridge = false;
        cfg.directory.ai_work_root_base = (root / "work").string();
        cfg.starlark_hook = hook;
        cfg.board_host = host.get();
        cfg.board_file_job = [this](const broker::CallerContext&, broker::BoardFileJob job,
                                    broker::BrokerConfig::AsyncToolAnswer answer) {
            if (!later) return false;
            jobs.push_back({std::move(job), std::move(answer)});
            return true;
        };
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
    fs::path files_dir() const { return root / "notes" / "files"; }
    // The directories of notes' files, and the file `name` in any of them.
    std::size_t kept() const {
        std::size_t n = 0;
        for (const auto& e : fs::directory_iterator(files_dir())) n += e.is_directory() ? 1u : 0u;
        return n;
    }
    std::string kept_file(const std::string& name) const {
        for (const auto& e : fs::directory_iterator(files_dir()))
            if (fs::exists(e.path() / name)) return read_file(e.path() / name);
        return {};
    }

    // With `later`, a verb's file work waits here, as it does on a worker of the engine's.
    struct Waiting {
        broker::BoardFileJob job;
        broker::BrokerConfig::AsyncToolAnswer answer;
    };
    bool later = false;
    std::vector<Waiting> jobs;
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
    // The files are kept beside the store, whole, and never in it.
    CHECK(w.kept() == 1);
    CHECK(w.kept_file("patch.diff") == read_file(w.work("emma") / "patch.diff"));
    CHECK(w.st->list("bus.board_attachment").empty());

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
    CHECK(w.kept() == 0);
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
    // Refused posts leave nothing: only the 10 MB note is on the board, and no staged file is left.
    const Answer b = w.call("emma", R"({"action":"board all"})");
    CHECK(count_of(b.text, "\nnb-") == 1);
    CHECK(w.kept() == 1);
    // 50 MB in all: a sixth file of 10 MB is one too many.
    std::string six;
    for (int i = 0; i < 6; ++i) {
        const std::string name = "ten" + std::to_string(i) + ".bin";
        fs::copy_file(w.work("emma") / "max.bin", w.work("emma") / name);
        six += (six.empty() ? "\"" : ",\"") + name + "\"";
    }
    const Answer sixty = w.call("emma", R"({"action":"board post","text":"x","attach":[)" + six + "]}");
    CHECK(!sixty.ok);
    CHECK_IN(sixty.text, "The files come to over 50 MB, the most one note may carry.");
    CHECK(w.kept() == 1);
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

// The store a post's commit goes to, on MemFs, and the board's files in a real directory.
struct FaultWorld {
    class FaultFs final : public store::MemFs {
    public:
        bool fail_dir_sync = false;
        store::Status sync_dir(const std::string& dir) override {
            if (fail_dir_sync) return store::Status::failed("injected directory sync failure");
            return store::MemFs::sync_dir(dir);
        }
    };
    fs::path root;
    FaultFs mfs;
    std::unique_ptr<store::Store> st;
    std::unique_ptr<engine::A2StoreBusBackend> backend;
    bus::ManualClock clock{1796000000000ULL};
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    std::unique_ptr<bus::BusEngine> b;
    std::unique_ptr<broker::BusBoardHost> host;

    explicit FaultWorld(const std::string& name) : root(fs::current_path() / name) {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "work" / "emma");
        write_file(root / "work" / "emma" / "a.txt", "bytes");
        CHECK(mfs.make_dir("/board").is_ok());
        open();
        CHECK(b->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
        CHECK(b->add_ai("emma").ok);
        std::string why;
        CHECK(host->open_files((root / "notes" / "files").string(), why));
    }
    void open() {
        host.reset();
        b.reset();
        backend.reset();
        st.reset();
        CHECK(store::Store::open(mfs, "/board", store::OpenOptions{}, st).is_ok() && st != nullptr);
        backend = std::make_unique<engine::A2StoreBusBackend>(*st);
        b = std::make_unique<bus::BusEngine>(*backend, clock, scanner, sink);
        host = std::make_unique<broker::BusBoardHost>(*b, *st);
    }
    broker::BrokerInfraResult post() {
        broker::BrokerDirectory dir;
        dir.owner = "glenn";
        dir.ai_work_root_base = (root / "work").string();
        broker::JsonValue args;
        std::string why;
        CHECK(broker::parse_json(R"({"action":"board post","text":"with a file","attach":["a.txt"]})", args, why));
        return broker::handle_board(World::caller("emma"), "board post", args, dir, host.get());
    }
    std::size_t kept() const {
        std::size_t n = 0;
        for (const auto& e : fs::directory_iterator(root / "notes" / "files")) n += e.is_directory() ? 1u : 0u;
        return n;
    }
};

// Row 3.8 BUS-2: when the note's commit is refused, nothing is posted, the answer says so, and neither the note nor its
// staged files are left.
void test_refused_post_leaves_nothing() {
    FaultWorld w("board-refused");
    w.mfs.fail_next_write(1000);
    const auto a = w.post();
    CHECK(!a.ok);
    CHECK_IN(a.text, "Nothing was posted");
    bus::BusState state;
    CHECK(w.b->snapshot_checked(state).ok);
    CHECK(state.board.empty());
    CHECK(w.kept() == 0);
}

// An uncertain commit (the batch reached the log, its final directory sync failed) may be durable: the poster is told
// it is not known whether the note was posted, never that nothing was posted, so it does not post it twice; and the
// files stay, so that the note has them if it was.
void test_uncertain_post_is_not_told_nothing() {
    FaultWorld w("board-uncertain");
    w.mfs.fail_dir_sync = true;
    const auto a = w.post();
    CHECK(!a.ok);
    CHECK_IN(a.text, "It is not known whether the note was posted");
    CHECK_OUT(a.text, "Nothing was posted");
    CHECK(w.kept() == 1);
    w.mfs.fail_dir_sync = false;
    w.open();
    std::string why;
    CHECK(w.host->open_files((w.root / "notes" / "files").string(), why));
    bus::BusState state;
    CHECK(w.b->snapshot_checked(state).ok);
    CHECK(state.board.size() == w.kept());
}

// A board that was given no directory takes notes, and refuses files rather than post a note without them.
void test_no_directory_no_files() {
    World w(fs::current_path() / "board-apart", true);
    broker::BusBoardHost bare(*w.eng, *w.st);
    broker::BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    cfg.directory.ai_work_root_base = (w.root / "work").string();
    cfg.directory.enable_host_nova_bridge = false;
    cfg.board_host = &bare;
    w.server = std::make_unique<broker::McpServer>(std::move(cfg));
    write_file(w.work("emma") / "a.txt", "bytes");
    const Answer a = w.call("emma", R"({"action":"board post","text":"with a file","attach":["a.txt"]})");
    CHECK(!a.ok);
    CHECK_IN(a.text, "Nothing was posted");
    CHECK(w.eng->snapshot().board.empty());
    CHECK(w.call("emma", R"({"action":"board post","text":"no files"})").ok);
    CHECK(w.eng->snapshot().board.size() == 1);
    w.server.reset();
}

std::uint64_t tree_bytes(const fs::path& p) {
    std::uint64_t n = 0;
    for (const auto& e : fs::recursive_directory_iterator(p))
        if (e.is_regular_file()) n += e.file_size();
    return n;
}

// One AI posts files without end: the store takes a note's own small record and none of its files, however large, and
// no copy is ever in memory whole (the largest block asked for, while 32 MB go through, is a small part of one
// file). Taken, the notes leave nothing on disk.
void test_store_and_memory_stay_flat() {
    World w(fs::current_path() / "flat", true);
    constexpr std::size_t kFile = 2u * 1024u * 1024u;
    constexpr int kPosts = 16;
    write_file(w.work("emma") / "big.bin", std::string(kFile, 'b'));
    CHECK(w.call("emma", R"({"action":"board post","text":"first, without a file"})").ok);
    const std::uint64_t before = tree_bytes(w.root / "store");
    std::vector<std::string> ids;
    g_largest = 0;
    for (int i = 0; i < kPosts; ++i) {
        const Answer a = w.call("emma", R"({"action":"board post","text":"another","attach":["big.bin"]})");
        CHECK(a.ok);
        ids.push_back(posted_id(a.text));
    }
    CHECK(tree_bytes(w.root / "store") - before < kFile / 8);
    CHECK(tree_bytes(w.files_dir()) == static_cast<std::uint64_t>(kPosts) * kFile);
    for (const std::string& id : ids) {
        CHECK(w.call("rowan", R"({"action":"board take","id":")" + id + R"("})").ok);
        CHECK(fs::file_size(w.work("rowan") / "big.bin") == kFile);
        fs::remove(w.work("rowan") / "big.bin");
    }
    CHECK(g_largest.load() < kFile / 8);
    CHECK(w.kept() == 0);
    CHECK(tree_bytes(w.root / "store") - before < kFile / 8);
}

// A verb with files waits for its copies off the loop: it answers nothing yet, changes nothing on the board, and other
// calls are answered meanwhile. A call dropped before its end (its connection closed) leaves no file.
void test_files_are_copied_off_the_loop() {
    World w(fs::current_path() / "later", true);
    w.later = true;
    write_file(w.work("emma") / "a.txt", "bytes");
    std::string answered;
    const auto post = [&] {
        return w.server->handle_json(
            World::caller("emma"),
            R"({"jsonrpc":"2.0","id":)" + std::to_string(w.next_id++) +
                R"(,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":{"action":"board post","text":"later","attach":["a.txt"]}}})",
            [&](std::string r) { answered = std::move(r); });
    };
    CHECK(post().empty());
    CHECK(w.jobs.size() == 1);
    CHECK(w.kept() == 0);
    CHECK_OUT(w.call("rowan", R"({"action":"board"})").text, "later");
    if (w.jobs.size() != 1) return;
    const std::atomic<bool> go_on{false};
    w.jobs[0].job.work(go_on);
    CHECK(answered.empty());
    CHECK_OUT(w.call("rowan", R"({"action":"board"})").text, "later");
    w.jobs[0].answer(w.jobs[0].job.finish());
    CHECK_IN(answered, "with 1 file(s)");
    CHECK_IN(w.call("rowan", R"({"action":"board"})").text, "later");
    w.jobs.clear();
    CHECK(w.kept() == 1);

    CHECK(post().empty());
    w.jobs[0].job.work(go_on);
    CHECK(w.kept() == 2);
    w.jobs.clear();
    // Dropping it, which may be done on the loop or under a lock, removes nothing itself: a worker does.
    CHECK(w.kept() == 2);
    CHECK(w.host->files()->has_doomed());
    w.host->files()->remove_doomed();
    CHECK(w.kept() == 1);

    // A note that could not be posted is refused before anything is copied, and a cancelled copy keeps nothing.
    const std::string too_long(4001, 'x');
    CHECK(!w.call("emma", R"({"action":"board post","text":")" + too_long + R"(","attach":["a.txt"]})").ok);
    CHECK(w.jobs.empty());
    CHECK(post().empty());
    const std::atomic<bool> stop{true};
    w.jobs[0].job.work(stop);
    CHECK(!w.jobs[0].job.finish().ok);
    w.jobs.clear();
    w.host->files()->remove_doomed();
    CHECK(w.kept() == 1);
    CHECK(w.eng->snapshot().board.size() == 1);
}

// The files of a note a build before this one posted, or an import wrote, are store records "<note id>/<name>": the
// start moves them out whole, the board gives them as any other, and what no note names is swept.
void test_files_leave_the_store() {
    const fs::path root = fs::current_path() / "moved";
    const std::string bytes(200000, 'k');
    std::string id;
    {
        World w(root, true);
        bus::BoardPostRequest req{"emma", {}, "imported", {}};
        const std::string sha = nexus::core::crypto::sha256_hex(
            reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        req.files.push_back(bus::NoteAttachment{"old.txt", {}, bytes.size(), sha});
        id = w.eng->board_post(req).id;
        CHECK(!id.empty());
        const auto put = [&](const std::string& note, const std::string& name) {
            store::AdditiveRecordBuilder rec(store::SchemaVersion{1, 0, 1});
            rec.add_str(note).add_str(name).add_u64(bytes.size()).add_str(sha).add_bytes(
                store::ByteSpan(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
            CHECK(w.st->transact([&](store::Transaction& tx) {
                return tx.put("bus.board_attachment", note + "/" + name, rec.finish(), store::SchemaVersion{1, 0, 1});
            }).is_ok());
        };
        put(id, "old.txt");
        put("nb-0000000000000001-999", "of-no-note.txt");
        write_file(w.files_dir() / id / "old.txt", bytes.substr(0, 1000));  // an earlier start was cut in the middle
        write_file(w.files_dir() / "f-left" / "part.bin", "a post was cut in the middle");
    }
    World again(root, false);
    CHECK(again.st->list("bus.board_attachment").empty());
    CHECK(again.kept() == 1);
    CHECK(again.kept_file("old.txt") == bytes);
    CHECK(again.call("rowan", R"({"action":"board take","id":")" + id + R"("})").ok);
    CHECK(read_file(again.work("rowan") / "old.txt") == bytes);
    CHECK(again.kept() == 0);
}

// A note whose record does not read at a start (damaged, or a newer build's) is set aside and may come back: its files
// stay, in the store or beside it, and so does every directory no note names, until no note is set aside.
void test_files_of_a_note_set_aside_stay() {
    const fs::path root = fs::current_path() / "aside";
    const std::string bytes(5000, 'q');
    std::string in_store, on_disk;
    store::Record in_store_rec, on_disk_rec;
    const auto put_raw = [](store::Store& st, const std::string& key, store::Bytes value) {
        CHECK(st.transact([&](store::Transaction& tx) {
            (void)tx.erase("bus.quarantine", "board/" + key);
            (void)tx.erase("bus.aside_owed", "board/" + key);
            return tx.put("bus.board", key, std::move(value));
        }).is_ok());
    };
    {
        World w(root, true);
        write_file(w.work("emma") / "new.txt", bytes);
        on_disk = posted_id(w.call("emma", R"({"action":"board post","text":"x","attach":["new.txt"]})").text);
        bus::BoardPostRequest req{"emma", {}, "imported", {}};
        const std::string sha = nexus::core::crypto::sha256_hex(
            reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
        req.files.push_back(bus::NoteAttachment{"old.txt", {}, bytes.size(), sha});
        in_store = w.eng->board_post(req).id;
        store::AdditiveRecordBuilder rec(store::SchemaVersion{1, 0, 1});
        rec.add_str(in_store).add_str("old.txt").add_u64(bytes.size()).add_str(sha).add_bytes(
            store::ByteSpan(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
        CHECK(w.st->transact([&](store::Transaction& tx) {
            return tx.put("bus.board_attachment", in_store + "/old.txt", rec.finish(), store::SchemaVersion{1, 0, 1});
        }).is_ok());
        CHECK(w.st->get_into("bus.board", in_store, in_store_rec) && w.st->get_into("bus.board", on_disk, on_disk_rec));
        const std::string bad = "not a note";
        for (const std::string& id : {in_store, on_disk}) put_raw(*w.st, id, store::Bytes(bad.begin(), bad.end()));
    }
    {
        World w(root, false);
        CHECK(w.st->list("bus.board_attachment").size() == 1);
        CHECK(w.kept_file("new.txt") == bytes);
        put_raw(*w.st, in_store, in_store_rec.value);
        put_raw(*w.st, on_disk, on_disk_rec.value);
    }
    World w(root, false);
    CHECK(w.st->list("bus.board_attachment").empty());
    for (const std::string& id : {in_store, on_disk})
        CHECK(w.call("rowan", R"({"action":"board take","id":")" + id + R"("})").ok);
    CHECK(read_file(w.work("rowan") / "old.txt") == bytes);
    CHECK(read_file(w.work("rowan") / "new.txt") == bytes);
}

// The notes a tick drops, however many, cost the loop no removal: their directories are named, and a worker has them.
void test_outdated_files_are_removed_off_the_loop() {
    World w(fs::current_path() / "outdated", true);
    write_file(w.work("emma") / "a.txt", "bytes");
    constexpr int kNotes = 8;
    for (int i = 0; i < kNotes; ++i) {
        const std::string id = posted_id(w.call("emma", R"({"action":"board post","text":"x","attach":["a.txt"]})").text);
        w.later = true;  // the copy is never made
        CHECK(w.server->handle_json(World::caller("rowan"),
                                    R"({"jsonrpc":"2.0","id":)" + std::to_string(w.next_id++) +
                                        R"(,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":{"action":"board take","id":")" +
                                        id + R"("}}})",
                                    [](std::string) {}).empty());
        w.jobs.clear();
        w.later = false;
    }
    CHECK(w.kept() == kNotes);
    w.clock.advance(bus::kTakenKeptMs + 1);
    (void)w.eng->tick();
    CHECK(w.host->doom_outdated());
    CHECK(w.kept() == kNotes);
    CHECK(w.eng->snapshot().board.empty());
    w.host->files()->remove_doomed();
    CHECK(w.kept() == 0);
    (void)w.eng->tick();
    CHECK(!w.host->doom_outdated());
}

// The engine's own wiring of that: a tick that drops a note submits one job, which removes its directory, and the next
// such tick submits another.
void test_engine_removes_outdated_files() {
    const fs::path root = fs::current_path() / "engine-clean";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    bus::ManualClock clock{1796000000000ULL};
    engine::EngineConfig cfg;
    cfg.state_dir = root.string();
    cfg.clock_override = &clock;
    cfg.async_jobs_manual_executor = true;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open(false).ok());
    CHECK(eng.bus().add_ai("emma").ok);
    for (const char* dir : {"f-one", "f-two"}) {
        write_file(root / "notes" / "files" / dir / "a.txt", "bytes");
        const auto rc = eng.bus().board_post(
            bus::BoardPostRequest{"emma", {}, "x", {bus::NoteAttachment{"a.txt", std::string(dir) + "/a.txt", 5, "00"}}});
        CHECK(rc.status.ok);
        CHECK(eng.bus().board_take("emma", rc.id).status.ok);
        clock.advance(bus::kTakenKeptMs + 1);
        (void)eng.tick_bus();
        (void)eng.tick_bus();  // while the job waits, no second one
        CHECK(fs::exists(root / "notes" / "files" / dir));
        CHECK(eng.async_jobs().running_job_count() == 1);
        CHECK(eng.async_jobs().run_next_manual_work());
        CHECK(!fs::exists(root / "notes" / "files" / dir));
        CHECK(eng.async_jobs().drain_completions() == 1);
    }
    eng.close();
}

// A file whose bytes are not the ones posted is not handed on, and nothing is left of it in the work directory.
void test_damaged_file_is_not_given() {
    World w(fs::current_path() / "damaged", true);
    write_file(w.work("emma") / "a.txt", "the bytes posted");
    const std::string id = posted_id(w.call("emma", R"({"action":"board post","text":"x","attach":["a.txt"]})").text);
    for (const auto& e : fs::directory_iterator(w.files_dir())) write_file(e.path() / "a.txt", "other bytes here");
    const Answer a = w.call("rowan", R"({"action":"board save","id":")" + id + R"("})");
    CHECK(!a.ok);
    CHECK_IN(a.text, "a.txt could not be copied");
    CHECK(!fs::exists(w.work("rowan") / "a.txt"));
}

}  // namespace

// Every block this program asks for goes by here, so a file held in memory whole is seen.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"  // the pair below is malloc and free
#endif
void* operator new(std::size_t size) {
    std::size_t was = g_largest.load();
    while (size > was && !g_largest.compare_exchange_weak(was, size)) {}
    if (void* p = std::malloc(size != 0 ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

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
    test_no_directory_no_files();
    test_store_and_memory_stay_flat();
    test_files_are_copied_off_the_loop();
    test_files_leave_the_store();
    test_damaged_file_is_not_given();
    test_files_of_a_note_set_aside_stay();
    test_outdated_files_are_removed_off_the_loop();
    test_engine_removes_outdated_files();
    test_uncertain_post_is_not_told_nothing();
    std::printf("app_engine_board_mcp_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
