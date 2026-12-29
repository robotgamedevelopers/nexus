// Unit test, row 1.16 part 2b (t-sp-instructions): CommittedDefinitionLoader reads an AI's committed definition with
// git run through the walled runner as that AI's own seat, off the loop, and finishes with exactly the text v1's
// resolve composes (policy/ai_identity.py: prefix, home line, registry row, then each file as committed at
// HEAD^{commit}), or v1's refusal. No git, process, socket or clock: the walled runner's backend answers in memory
// (committed_definition_rig.h) and the async coordinator runs by hand. Files only in this test's working directory.
#include "app/engine/committed_definition.h"
#include "committed_definition_rig.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace drv = nexus::app::drivers;
namespace rig = committed_rig;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

struct Done {
    std::string session;
    std::uint64_t generation = 0;
    drv::Status status = drv::Status::ok();
    drv::CommittedInstructionsResult result;
};

// One seat ("nova", walled unless admin) whose home is a directory of this test's own.
struct Rig {
    fs::path root;
    fs::path home;
    engine::AsyncJobCoordinator coord{/*manual_executor=*/true};
    rig::StandInWall wall;
    std::shared_ptr<rig::GitBackend> backend = std::make_shared<rig::GitBackend>();
    std::optional<engine::WalledProcessRunner> runner;
    std::optional<engine::CommittedDefinitionLoader> loader;
    std::vector<Done> done;
    std::vector<std::string> asked;    // the AIs whose row was asked of the registry
    engine::RegistryLanded pending;    // the registry run out
    bool admin = false;
    bool seat_known = true;
    std::map<std::string, engine::AsyncConnectionTag> conns;

    std::vector<std::string> other_tab;  // what the same AI's other session writes

    explicit Rig(const std::string& name, std::string git = "/usr/bin/git") {
        root = fs::current_path() / ("committed-" + name);
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "home", ec);
        fs::create_directories(root / "bin", ec);
        fs::permissions(root / "bin", fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                          fs::perms::others_read | fs::perms::others_exec,
                        fs::perm_options::replace, ec);
        home = fs::canonical(root / "home", ec);
        rig::Checkout k;
        k.top = home.string();
        k.files["README.md"] = {"100644", "# Nova\nCommitted words.\n"};
        k.files["notes/AGENTS.md"] = {"100755", "RULE-ONE\n"};
        backend->checkouts[home.string()] = k;

        engine::WalledRunnerConfig cfg;
        cfg.state_dir = (root / "state").string();
        cfg.pinned_helper_dir = (root / "bin").string();
        cfg.wall_builder = &wall;
        cfg.backend = backend;
        cfg.clock_ms = [] { return std::uint64_t{1000}; };
        cfg.seat_lookup = [this](std::string_view caller, engine::AsyncConnectionTag)
            -> std::optional<engine::WalledSeatConfig> {
            if (!seat_known || caller != "nova") return std::nullopt;
            engine::WalledSeatConfig sc;
            sc.seat_name = "nova";
            sc.session_id = "7";
            sc.is_admin = admin;
            sc.rw_roots = {home.string()};
            sc.ai_writes = other_tab;
            return sc;
        };
        runner.emplace(coord, cfg);
        engine::CommittedLoadConfig lcfg;
        lcfg.git_program = std::move(git);
        loader.emplace(
            *runner,
            [this](const std::string& session, const std::string&) {
                auto it = conns.find(session);
                if (it == conns.end()) it = conns.emplace(session, coord.open_connection(100 + conns.size())).first;
                return it->second;
            },
            lcfg,
            [this](const std::string& s, std::uint64_t g, const drv::Status& st,
                   const drv::CommittedInstructionsResult& r) { done.push_back(Done{s, g, st, r}); },
            nullptr,
            [this](const std::string&, const std::string& ai, engine::RegistryLanded landed) {
                asked.push_back(ai);
                pending = std::move(landed);
                return nexus::core::platform::Status{};
            });
    }
    ~Rig() {
        loader.reset();
        coord.shutdown();
        runner.reset();
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    drv::CommittedInstructionsRequest def() const {
        drv::CommittedInstructionsRequest d;
        d.ai_name = "nova";
        d.harness = "codex";
        d.model = "gpt-made-up";
        d.pronouns = "they/them";
        d.home_repo_dir = home.string();
        d.prefix = "You are Nova, a made-up AI.";
        d.files = {"README.md", "notes/AGENTS.md"};
        return d;
    }

    // One queued run, then its answer on the loop. False when nothing was queued.
    bool step() {
        if (!coord.run_next_manual_work()) return false;
        (void)coord.drain_completions();
        return true;
    }
    int run_all() {
        int n = 0;
        while (n < 1000 && step()) ++n;
        return n;
    }
};

// v1's resolve text for Rig::def(), built here the way v1 builds it ("\n\n".join(pieces)).
std::string v1_text(const Rig& r) {
    return "You are Nova, a made-up AI.\n\nHome checkout: " + r.home.string() +
           "\n\nnova-config friend: {\"name\": \"nova\", \"harness\": \"codex\", \"model\": \"gpt-made-up\", "
           "\"pronouns\": \"they/them\"}\n\n# README.md\n\n# Nova\nCommitted words.\n\n\n# notes/AGENTS.md\n\nRULE-ONE\n";
}

void whole_load_walled_and_off_the_loop() {
    Rig r("whole");
    const std::uint64_t g = r.loader->load("7", r.def());
    // load() returns with the first run queued and nothing finished: the loop never waits on git.
    CHECK(r.done.empty());
    CHECK(r.backend->argvs.empty());
    const auto v = r.loader->view("7");
    CHECK(v.has_value() && v->in_flight && v->runs == 1 && v->phase == engine::CommittedLoadPhase::Waiting);
    CHECK(r.run_all() == 8);  // two rev-parse, then ls-tree, cat-file -s and cat-file blob for each of two files
    CHECK(r.done.size() == 1);
    if (r.done.size() != 1) return;
    CHECK(r.done[0].session == "7" && r.done[0].generation == g);
    CHECK(r.done[0].status.is_ok());
    CHECK(r.done[0].result.prompt_text == v1_text(r));
    if (r.done[0].result.prompt_text != v1_text(r)) std::fprintf(stderr, "got:\n%s\n", r.done[0].result.prompt_text.c_str());
    CHECK(r.done[0].result.commit_sha == rig::kRevision);
    // Each run was git in the home, behind the seat's own wall, and in v1's order.
    const std::vector<std::vector<std::string>> order = {
        {"rev-parse", "--show-toplevel"},
        {"rev-parse", "--verify", "HEAD^{commit}"},
        {"ls-tree", "-z", rig::kRevision, "--", "README.md"},
        {"cat-file", "-s", std::string(rig::kRevision) + ":README.md"},
        {"cat-file", "blob", std::string(rig::kRevision) + ":README.md"},
        {"ls-tree", "-z", rig::kRevision, "--", "notes/AGENTS.md"},
        {"cat-file", "-s", std::string(rig::kRevision) + ":notes/AGENTS.md"},
        {"cat-file", "blob", std::string(rig::kRevision) + ":notes/AGENTS.md"},
    };
    CHECK(r.backend->argvs.size() == order.size());
    for (std::size_t i = 0; i < r.backend->argvs.size() && i < order.size(); ++i) {
        const auto& a = r.backend->argvs[i];
        CHECK(a.size() > 7 && a[0] == rig::kWallExec && a[1] == "--seat" && a[2] == "nova" && a[3] == "--");
        CHECK(a.size() > 6 && a[4] == "/usr/bin/git" && a[5] == "-C" && a[6] == r.home.string());
        CHECK(rig::git_args_of(a) == order[i]);
    }
    const auto after = r.loader->view("7");
    CHECK(after.has_value() && after->phase == engine::CommittedLoadPhase::Done && !after->in_flight);
}

void the_same_text_as_the_reader_itself() {
    // The loader adds no words of its own: over the same answers the reader, run directly, gives the same bytes.
    Rig r("same");
    (void)r.loader->load("7", r.def());
    r.run_all();
    drv::CommittedInstructionsResult direct;
    const auto& k = r.backend->checkouts.at(r.home.string());
    const drv::GitRunner git = [&](const std::string&, const std::vector<std::string>& args,
                                   drv::GitExecResult& out) -> drv::Status {
        std::vector<std::string> argv{"git", "-C", r.home.string()};
        argv.insert(argv.end(), args.begin(), args.end());
        rig::GitBackend b;
        b.checkouts[r.home.string()] = k;
        nexus::app::engine::WalledPreparedSpawn p;
        p.argv = argv;
        std::atomic<bool> cancel{false};
        nexus::app::engine::WalledBackendCallbacks cb;
        cb.on_raw_chunk = [&](nexus::app::engine::WalledStreamKind, std::string_view t) { out.stdout_bytes += t; };
        nexus::app::engine::WalledBackendOutcome o;
        (void)b.execute(p, {}, 0, cancel, cb, o);
        out.exit_status = o.exit_code;
        return drv::Status::ok();
    };
    CHECK(drv::read_committed_instructions(r.def(), direct, git).is_ok());
    CHECK(r.done.size() == 1 && r.done[0].result.prompt_text == direct.prompt_text);
    CHECK(r.done.size() == 1 && r.done[0].result.sha256_hex == direct.sha256_hex);
}

void superseded_and_forgotten() {
    Rig r("supersede");
    const std::uint64_t g1 = r.loader->load("7", r.def());
    const std::uint64_t g2 = r.loader->load("7", r.def());
    CHECK(g2 > g1);
    auto v = r.loader->view("7");
    CHECK(v.has_value() && v->generation == g2 && v->stale_in_flight == 1);
    r.run_all();
    CHECK(r.done.size() == 1);
    CHECK(!r.done.empty() && r.done[0].generation == g2 && r.done[0].status.is_ok());
    v = r.loader->view("7");
    CHECK(v.has_value() && v->stale_in_flight == 0);

    Rig f("forget");
    (void)f.loader->load("7", f.def());
    f.loader->forget("7");
    auto fv = f.loader->view("7");
    CHECK(fv.has_value() && fv->stale_in_flight == 1);
    f.run_all();
    CHECK(f.done.empty());  // the answer that landed after forget() finished nothing
    CHECK(!f.loader->view("7").has_value());
    CHECK(f.backend->argvs.size() == 1);  // and asked for no next run
}

// One refusal case: the load finishes refused, with v1's words in its message, and makes no run past the refusal.
void refused(const char* name, const std::function<void(Rig&)>& setup, const std::string& words,
             std::size_t max_runs) {
    Rig r(name);
    setup(r);
    (void)r.loader->load("7", r.def());
    r.run_all();
    CHECK(r.done.size() == 1);
    if (r.done.size() != 1) return;
    CHECK(!r.done[0].status.is_ok());
    CHECK(r.done[0].result.prompt_text.empty());
    CHECK(r.done[0].status.message().find(words) != std::string::npos);
    if (r.done[0].status.message().find(words) == std::string::npos)
        std::fprintf(stderr, "%s: %s\n", name, r.done[0].status.message().c_str());
    CHECK(r.backend->argvs.size() <= max_runs);
}

void every_refusal() {
    auto k = [](Rig& r) -> rig::Checkout& { return r.backend->checkouts.at(r.home.string()); };
    // v1: "<name>'s home must be the root of its checkout".
    refused("not-root", [&](Rig& r) { k(r).top = r.root.string(); }, "home must be the root of its git checkout", 1);
    refused("not-a-repo", [&](Rig& r) { k(r).fail["rev-parse"] = 128; }, "is not a git repository", 1);
    refused("no-head", [&](Rig& r) { k(r).has_head = false; }, "has no committed HEAD^{commit}", 2);
    // v1: "<file> is not a committed regular file".
    refused("a-tree", [&](Rig& r) { k(r).files["README.md"].first = "040000"; },
            "README.md is not a committed regular file", 3);
    refused("not-committed", [&](Rig& r) { k(r).files.erase("README.md"); },
            "README.md is not a committed regular file", 3);
    // v1 committed_home_file: the size first; one past the bound is never read (no cat-file blob run).
    refused("too-big",
            [&](Rig& r) { k(r).files["README.md"].second.assign(drv::kMaxStartupContextBytes + 1, 'a'); },
            "README.md exceeds the startup context limit", 4);
    refused("empty", [&](Rig& r) { k(r).files["README.md"].second = " \n"; }, "must be non-empty UTF-8 text", 5);
    refused("not-utf8", [&](Rig& r) { k(r).files["README.md"].second = "caf\xe9 rules\n"; },
            "must be non-empty UTF-8 text", 5);
    refused("timed-out", [&](Rig& r) { r.backend->time_out_next = true; }, "could not be read in its wall: git it timed out", 1);
    // An answer past the runner's bound is never taken as whole: refused at once (in whichever words the reader
    // gives for what reached it), with no next run.
    refused("cut", [&](Rig& r) { r.backend->cut_next = true; }, "nova", 1);
    // The wall refuses an unknown seat before anything runs.
    refused("no-seat", [&](Rig& r) { r.seat_known = false; }, "could not be read in its wall", 0);
}

// v1 resolve: a home that is a link to its checkout is read there, and the home line names both.
void a_home_through_a_link() {
    Rig r("linked");
    const fs::path link = r.root / "linked-home";
    fs::create_directory_symlink(r.home, link);
    auto d = r.def();
    d.home_repo_dir = link.string();
    (void)r.loader->load("7", d);
    CHECK(r.run_all() == 8);
    CHECK(r.done.size() == 1 && r.done[0].status.is_ok());
    if (r.done.empty()) return;
    if (!r.done[0].status.is_ok()) std::fprintf(stderr, "linked: %s\n", r.done[0].status.message().c_str());
    CHECK(r.done[0].result.prompt_text.find("Home checkout: " + r.home.string() + " (the same folder as " +
                                            link.string() + ", a link to it)") != std::string::npos);
    for (const auto& a : r.backend->argvs) CHECK(a.size() > 6 && a[6] == r.home.string());
}

// v1's whole resolve: the registry's row, then its home. The row's home need not be where the AI works; the wall reads
// it for the run. An answer for a superseded load is dropped, and a registry that fails is the load's refusal.
void from_the_registry() {
    Rig r("registry");
    const fs::path away = r.root / "away";
    fs::create_directories(away);
    rig::Checkout k = r.backend->checkouts.at(r.home.string());
    k.top = fs::canonical(away).string();
    r.backend->checkouts[k.top] = k;
    const std::string row = R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"nova",)"
                            R"("harness":"codex","enabled":true,"note":"","startup":{"home":")" + k.top +
                            R"(","prefix":"P","files":["README.md"]}}}]})";
    (void)r.loader->load_from_registry("7", "nova", "codex");
    CHECK(r.asked == std::vector<std::string>{"nova"} && r.done.empty() && r.backend->argvs.empty());
    const auto stale = r.pending;
    (void)r.loader->load_from_registry("7", "nova", "codex");
    CHECK(r.loader->view("7")->stale_in_flight == 1);
    stale(false, "late");
    CHECK(r.done.empty() && r.loader->view("7")->stale_in_flight == 0);
    r.pending(true, row);
    CHECK(r.run_all() == 5);
    CHECK(r.done.size() == 1 && r.done[0].status.is_ok());
    if (r.done.empty()) return;
    if (!r.done[0].status.is_ok()) std::fprintf(stderr, "registry: %s\n", r.done[0].status.message().c_str());
    CHECK(r.done[0].result.prompt_text == "P\n\nHome checkout: " + k.top +
          "\n\nnova-config friend: {\"name\": \"nova\", \"harness\": \"codex\", \"note\": \"\"}\n\n"
          "# README.md\n\n# Nova\nCommitted words.\n");
    (void)r.loader->load_from_registry("7", "nova", "codex");
    r.pending(false, "it exited 1");
    CHECK(r.done.size() == 2 && !r.done[1].status.is_ok() &&
          r.done[1].status.message() == "nova-config could not read nova's definition: it exited 1");
    // It may pass by itself, so it is a failure; an AI that is not there or is disabled is a refusal.
    CHECK(r.done.size() == 2 && r.done[1].status.code() == drv::Status::Code::Failed);
    (void)r.loader->load_from_registry("7", "nova", "codex");
    r.pending(true, R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"nova","enabled":false}}]})");
    CHECK(r.done.size() == 3 && r.done[2].status.code() == drv::Status::Code::Refused);
}

// v1 takes up to 32 files, and with the registry's own run that is the most a load makes.
void as_many_files_as_v1_takes() {
    Rig r("many");
    auto& files = r.backend->checkouts.at(r.home.string()).files;
    std::string names;
    for (int i = 0; i < 32; ++i) {
        const std::string name = "f" + std::to_string(i) + ".md";
        files[name] = {"100644", "WORD-" + std::to_string(i) + "\n"};
        names += (i ? ",\"" : "\"") + name + "\"";
    }
    (void)r.loader->load_from_registry("7", "nova", "codex");
    r.pending(true, R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"nova","harness":"codex",)"
                    R"("enabled":true,"note":"","startup":{"home":")" + r.home.string() + R"(","prefix":"P","files":[)" +
                        names + "]}}}]}");
    CHECK(r.run_all() == 98);
    CHECK(r.done.size() == 1 && r.done[0].status.is_ok());
    if (!r.done.empty() && !r.done[0].status.is_ok()) std::fprintf(stderr, "many: %s\n", r.done[0].status.message().c_str());
    CHECK(!r.done.empty() && r.done[0].result.prompt_text.find("WORD-31") != std::string::npos);
}

// The server's read of a home follows the owner's links, never one the AI could have made: a link in a directory the
// AI writes that leads out of it is refused before any run.
void a_home_the_ai_moved() {
    Rig r("moved");
    const fs::path other = r.root / "other";
    fs::create_directories(other / "deep");
    rig::Checkout k = r.backend->checkouts.at(r.home.string());
    k.top = fs::canonical(other / "deep").string();
    r.backend->checkouts[k.top] = k;
    fs::create_directory_symlink(other, r.home / "sub");
    auto d = r.def();
    for (const fs::path& named : {r.home / "sub" / "deep", r.root / "owner-link"}) {
        // The second is the owner's own link, and it leads through the AI's.
        std::error_code ec;
        if (named.filename() == "owner-link") fs::create_directory_symlink(r.home / "sub" / "deep", named, ec);
        d.home_repo_dir = named.string();
        const std::size_t before = r.done.size();
        (void)r.loader->load("7", d);
        CHECK(r.done.size() == before + 1 && !r.done.back().status.is_ok());
        CHECK(r.done.back().status.message().find("goes through a link in a directory the AI writes") != std::string::npos);
    }
    CHECK(r.backend->argvs.empty());
    // A link the AI made from another of its tabs, in a directory this one does not write.
    fs::create_directories(r.root / "tab2");
    r.other_tab = {fs::canonical(r.root / "tab2").string()};
    fs::create_directory_symlink(other / "deep", r.root / "tab2" / "home");
    d.home_repo_dir = (r.root / "tab2" / "home").string();
    (void)r.loader->load("7", d);
    CHECK(r.done.size() == 3 && !r.done.back().status.is_ok() && r.backend->argvs.empty());
    fs::create_directory_symlink(other / "deep", r.root / "owners");
    d.home_repo_dir = (r.root / "owners").string();
    (void)r.loader->load("7", d);
    CHECK(r.run_all() == 8);
    CHECK(r.done.back().status.is_ok());
}

// The AI's stop is not the server's: a read under way, or begun while the AI is stopped (/restart), goes on.
void a_stopped_ai_is_still_read() {
    Rig r("stopped");
    (void)r.loader->load("7", r.def());
    CHECK(r.step());
    r.coord.on_ai_stopped("nova");
    CHECK(r.run_all() == 7);
    CHECK(r.done.size() == 1 && r.done[0].status.is_ok());
    (void)r.loader->load("7", r.def());
    CHECK(r.run_all() == 8);
    CHECK(r.done.size() == 2 && r.done[1].status.is_ok());
}

void no_git_program() {
    Rig r("no-git", "");
    (void)r.loader->load("7", r.def());
    CHECK(r.done.size() == 1);
    CHECK(!r.done.empty() && !r.done[0].status.is_ok() &&
          r.done[0].status.message().find("no git program") != std::string::npos);
    CHECK(r.backend->argvs.empty());
}

void admin_runs_unwalled_as_in_v1() {
    // The admin AI's commands run without a wall (v1: --no-sandbox); its git runs are not wrapped either.
    Rig r("admin");
    r.admin = true;
    (void)r.loader->load("7", r.def());
    r.run_all();
    CHECK(r.done.size() == 1 && r.done[0].status.is_ok());
    CHECK(!r.backend->argvs.empty() && r.backend->argvs[0][0] == "/usr/bin/git");
}

void registry_row_as_v1_writes_it() {
    // v1: json.dumps(definition, ensure_ascii=False): the row's order, ", " and ": ", a quote, a newline and a control
    // byte escaped, UTF-8 as it is, and a field the row lacks left out. Python's own answer for this row:
    // {"name": "nova", "harness": "codex", "pronouns": "they/them", "note": "say \"hi\"\nna\u00efve\u0001"} with
    // ensure_ascii=False writing the i-diaeresis as its two UTF-8 bytes.
    Rig r("row");
    auto d = r.def();
    d.model.clear();
    d.note = "say \"hi\"\nna\xc3\xafve\x01";
    (void)r.loader->load("7", d);
    r.run_all();
    const std::string want = "nova-config friend: {\"name\": \"nova\", \"harness\": \"codex\", \"pronouns\": "
                             "\"they/them\", \"note\": \"say \\\"hi\\\"\\nna\xc3\xafve\\u0001\"}\n\n# README.md";
    CHECK(r.done.size() == 1 && r.done[0].result.prompt_text.find(want) != std::string::npos);
    if (!r.done.empty() && r.done[0].result.prompt_text.find(want) == std::string::npos)
        std::fprintf(stderr, "row:\n%s\n", r.done[0].result.prompt_text.c_str());
}

void which_git() {
    const std::vector<std::string> reach = {"/usr", "/bin", "/opt/homebrew", "/opt/local"};
    const auto of = [&](const std::string& path, std::vector<std::string> there) {
        return engine::git_of(path, reach, [there = std::move(there)](const std::string& p) {
            for (const auto& t : there) if (t == p) return true;
            return false;
        });
    };
    const std::string own = "/Users/pat/bin:/Users/pat/.shims:/usr/bin:/bin:/opt/local/bin";
    // The person's own git, which no walled AI may run, is not taken, wherever his shell puts it.
    CHECK(of(own, {"/Users/pat/bin/git", "/Users/pat/.shims/git", "/usr/bin/git"}) == "/usr/bin/git");
    CHECK(of(own, {"/Users/pat/bin/git", "/usr/bin/git", "/opt/homebrew/bin/git"}) == "/opt/homebrew/bin/git");
    CHECK(of(own, {"/usr/bin/git", "/usr/local/bin/git"}) == "/usr/local/bin/git");
    CHECK(of(own, {"/usr/bin/git", "/opt/local/bin/git"}) == "/opt/local/bin/git");
    CHECK(of("", {"/usr/bin/git"}) == "/usr/bin/git");
    CHECK(of("/usrs/bin:/usr/../Users/pat/bin", {"/usrs/bin/git", "/usr/../Users/pat/bin/git"}).empty());
    CHECK(of(own, {"/Users/pat/bin/git"}).empty());
}

}  // namespace

int main() {
    which_git();
    whole_load_walled_and_off_the_loop();
    the_same_text_as_the_reader_itself();
    registry_row_as_v1_writes_it();
    superseded_and_forgotten();
    every_refusal();
    a_home_through_a_link();
    from_the_registry();
    as_many_files_as_v1_takes();
    a_home_the_ai_moved();
    a_stopped_ai_is_still_read();
    no_git_program();
    admin_runs_unwalled_as_in_v1();
    std::printf("app_engine_committed_definition_unit_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
