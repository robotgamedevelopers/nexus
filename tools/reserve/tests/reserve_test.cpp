// Unit tests for the folded reserve helper. Fixed clock, no sleeps, no sockets, no network.
#include "internal.h"
#include "reserve.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_fails = 0;
int g_passes = 0;

void check(bool ok, const char* expr, const char* file, int line) {
    if (ok) {
        ++g_passes;
        return;
    }
    ++g_fails;
    std::fprintf(stderr, "%s:%d: FAILED: %s\n", file, line, expr);
}

#define CHECK(c) check((c), #c, __FILE__, __LINE__)

class TempDir {
public:
    TempDir() {
        const char* env = std::getenv("TMPDIR");
        std::string base = (env != nullptr && env[0] != '\0') ? env : "/tmp";
        while (base.size() > 1 && base.back() == '/') base.pop_back();
        std::string tmpl = base + "/nexus-reserve-test-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        if (::mkdtemp(buf.data()) == nullptr) std::fprintf(stderr, "mkdtemp: %s\n", std::strerror(errno));
        else path = buf.data();
    }
    ~TempDir() {
        if (!path.empty()) remove_tree(path);
    }
    std::string path;

private:
    static void remove_tree(const std::string& p) {
        struct stat st {};
        if (::lstat(p.c_str(), &st) != 0) return;
        if (S_ISDIR(st.st_mode)) {
            // POSIX directory walk is local and does not follow links out of the temp tree.
            DIR* d = ::opendir(p.c_str());
            if (d != nullptr) {
                while (dirent* ent = ::readdir(d)) {
                    if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
                    remove_tree(p + "/" + ent->d_name);
                }
                ::closedir(d);
            }
            ::rmdir(p.c_str());
        } else {
            ::unlink(p.c_str());
        }
    }
};

bool write_file(const std::string& path, const std::string& data, mode_t mode) {
    const int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    std::size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    ::close(fd);
    return ::chmod(path.c_str(), mode) == 0;
}

struct Seq {
    std::mutex mu;
    unsigned n = 1;
    bool fill(unsigned char* dst, std::size_t len) {
        std::lock_guard<std::mutex> lock(mu);
        std::memset(dst, 0, len);
        if (len >= 4) {
            dst[len - 1] = static_cast<unsigned char>(n);
            dst[len - 2] = static_cast<unsigned char>(n >> 8);
            dst[len - 3] = static_cast<unsigned char>(n >> 16);
            dst[len - 4] = static_cast<unsigned char>(n >> 24);
        }
        ++n;
        return true;
    }
};

nexus::reserve::CallOptions options(Seq& seq) {
    nexus::reserve::CallOptions opt;
    opt.now = [] { return std::int64_t{1700000000}; };
    opt.random = [&seq](unsigned char* dst, std::size_t n) { return seq.fill(dst, n); };
    return opt;
}

void test_expiry_and_stale_token() {
    Seq seq;
    auto random = [&seq](unsigned char* dst, std::size_t n) { return seq.fill(dst, n); };
    std::map<std::string, nexus::reserve::Lease> leases;
    nexus::reserve::Request acquire;
    acquire.action = "acquire";
    const auto first = nexus::reserve::transition(acquire, "1", leases, 1, 100, random);
    CHECK(first.status.ok());
    CHECK(first.reply.held.has_value());
    const auto again = nexus::reserve::transition(acquire, "1", leases, 1, 101, random);
    CHECK(again.status.ok());
    CHECK(!again.changed);
    CHECK(again.reply.held->lease == first.reply.held->lease);
    CHECK(again.reply.held->until == first.reply.held->until);
    const auto next = nexus::reserve::transition(acquire, "1", leases, 1, first.reply.held->until, random);
    CHECK(next.status.ok());
    CHECK(next.reply.held->lease != first.reply.held->lease);
    for (const char* action : {"renew", "release"}) {
        nexus::reserve::Request stale;
        stale.action = action;
        stale.lease = first.reply.held->lease;
        const auto bad = nexus::reserve::transition(stale, "1", leases, 1, first.reply.held->until, random);
        CHECK(!bad.status.ok());
        CHECK(!bad.changed);
    }
    CHECK(leases["1"].token == next.reply.held->lease);
    CHECK(leases["1"].until == next.reply.held->until);
}

void test_slots_are_the_number_to_take() {
    Seq seq;
    auto random = [&seq](unsigned char* dst, std::size_t n) { return seq.fill(dst, n); };
    std::map<std::string, nexus::reserve::Lease> leases;
    nexus::reserve::Request a;
    a.action = "acquire";
    a.slots = 1;
    a.job = true;
    auto got = nexus::reserve::transition(a, "1", leases, 8, 100, random);
    CHECK(got.status.ok());
    CHECK(got.reply.state == "held");
    CHECK(got.reply.available == 7);
    a.job = false;
    a.slots = 6;
    got = nexus::reserve::transition(a, "2", leases, 8, 100, random);
    CHECK(got.status.ok());
    CHECK(got.reply.state == "held");
    CHECK(got.reply.available == 1);
    CHECK(got.reply.held->slots == 6);
    a.slots = 2;
    got = nexus::reserve::transition(a, "3", leases, 8, 100, random);
    CHECK(got.status.ok());
    CHECK(got.reply.state == "busy");
    CHECK(!got.changed);
    CHECK(got.reply.available == 1);
    CHECK(leases.size() == 2);
    a.slots.reset();
    got = nexus::reserve::transition(a, "3", leases, 8, 100, random);
    CHECK(got.status.ok());
    CHECK(got.reply.state == "held");
    CHECK(got.reply.available == 0);
    nexus::reserve::Request rel;
    rel.action = "release";
    rel.lease = leases["2"].token;
    got = nexus::reserve::transition(rel, "2", leases, 8, 100, random);
    CHECK(got.status.ok());
    CHECK(got.reply.state == "released");
    CHECK(got.reply.available == 6);
    nexus::reserve::Request bad;
    bad.action = "acquire";
    bad.slots = 9;
    auto denied = nexus::reserve::transition(bad, "4", leases, 8, 100, random);
    CHECK(!denied.status.ok());
    CHECK(!denied.changed);
    bad.slots = 0;
    denied = nexus::reserve::transition(bad, "4", leases, 8, 100, random);
    CHECK(!denied.status.ok());
    bad.slots = 2;
    bad.exclusive = true;
    denied = nexus::reserve::transition(bad, "4", leases, 8, 100, random);
    CHECK(!denied.status.ok());
    bad.action = "status";
    bad.exclusive.reset();
    bad.slots = 1;
    denied = nexus::reserve::transition(bad, "4", leases, 8, 100, random);
    CHECK(!denied.status.ok());
    std::map<std::string, nexus::reserve::Lease> old;
    old["5"].token = leases["1"].token;
    old["5"].until = 1000;
    nexus::reserve::Request status;
    status.action = "status";
    got = nexus::reserve::transition(status, "6", old, 3, 100, random);
    CHECK(got.status.ok());
    CHECK(got.reply.available == 2);
}

void test_ledger_keeps_the_model() {
    constexpr int capacity = 3;
    const char* owners[] = {"1", "2", "3"};
    for (int seed = 1; seed <= 200; ++seed) {
        std::mt19937 rng(static_cast<std::uint32_t>(seed));
        auto draw = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
        std::map<std::string, nexus::reserve::Lease> leases;
        std::int64_t now = 1000;
        Seq seq;
        auto random = [&seq](unsigned char* dst, std::size_t n) { return seq.fill(dst, n); };
        for (int step = 0; step < 60; ++step) {
            const std::string owner = owners[draw(3)];
            nexus::reserve::Request req;
            switch (draw(5)) {
            case 0:
            case 1:
                req.action = "acquire";
                req.slots = 1 + draw(capacity);
                break;
            case 2:
                req.action = "acquire";
                req.exclusive = true;
                break;
            case 3: {
                req.action = "release";
                const auto it = leases.find(owner);
                req.lease = it == leases.end() ? "00" : it->second.token;
                if (req.lease.empty()) req.lease = "00";
                break;
            }
            default:
                now += static_cast<std::int64_t>(draw(20)) * 60;
                req.action = "status";
                break;
            }
            const auto got = nexus::reserve::transition(req, owner, leases, capacity, now, random);
            if (!got.status.ok() && req.action != "release" && req.action != "acquire") {
                std::fprintf(stderr, "seed %d step %d: %s\n", seed, step, got.status.error.c_str());
                CHECK(false);
                return;
            }
            long long used = 0;
            int exclusive = 0;
            for (const auto& row : leases) {
                used += row.second.taken(capacity);
                if (row.second.exclusive) ++exclusive;
            }
            CHECK(used <= capacity);
            CHECK(exclusive == 0 || leases.size() == 1);
            if (got.status.ok()) CHECK(got.reply.available == capacity - static_cast<int>(used));
        }
    }
}

void test_watch() {
    auto run = [](int parent_lives, int group_lives, bool want_kill, int sleeps) {
        int parent_checks = 0;
        int group_checks = 0;
        int kills = 0;
        std::vector<std::int64_t> slept;
        nexus::reserve::Guard guard;
        guard.parent_gone = [&] {
            ++parent_checks;
            return parent_checks > parent_lives;
        };
        guard.group_gone = [&] {
            ++group_checks;
            return group_checks > group_lives;
        };
        guard.kill_group = [&] { ++kills; };
        guard.sleep_ms = [&](std::int64_t ms) { slept.push_back(ms); };
        const bool killed = nexus::reserve::watch(guard);
        CHECK(killed == want_kill);
        CHECK(kills == (want_kill ? 1 : 0));
        // sleeps < 0: the Go test does not count polls when the group ends first.
        if (sleeps >= 0) CHECK(static_cast<int>(slept.size()) == sleeps);
        for (std::int64_t ms : slept) CHECK(ms == nexus::reserve::kPollMs);
    };
    run(2, 100, true, 2);
    run(100, 3, false, -1);
    run(0, 0, false, 0);

    // Watchdog runs cleanup after killing an orphaned group, and does not run it when the parent is still alive.
    {
        int kills = 0;
        int cleanups = 0;
        bool gone = false;
        nexus::reserve::Guard guard;
        guard.parent_gone = [] { return true; };
        guard.group_gone = [&] { return gone; };
        guard.kill_group = [&] {
            ++kills;
            gone = true;
        };
        guard.sleep_ms = [](std::int64_t) {};
        guard.cleanup = [&] { ++cleanups; };
        CHECK(nexus::reserve::watch(guard));
        CHECK(kills == 1);
        CHECK(cleanups == 1);
    }
    {
        int cleanups = 0;
        nexus::reserve::Guard guard;
        guard.parent_gone = [] { return false; };
        guard.group_gone = [] { return true; };
        guard.kill_group = [] {};
        guard.sleep_ms = [](std::int64_t) {};
        guard.cleanup = [&] { ++cleanups; };
        CHECK(!nexus::reserve::watch(guard));
        CHECK(cleanups == 0);
    }
    {
        char a0[] = "nexus-reserve";
        char a1[] = "--watch";
        char a2[] = "123";
        char a3[] = "456";
        char a4[] = "/tmp/nexus-project-abc123";
        char* av[] = {a0, a1, a2, a3, a4};
        int ppid = 0;
        int pgid = 0;
        std::string scratch;
        std::string err;
        CHECK(nexus::reserve::watch_invocation(5, av, ppid, pgid, scratch, err) == 1);
        CHECK(ppid == 123);
        CHECK(pgid == 456);
        CHECK(scratch == "/tmp/nexus-project-abc123");
    }
}

void test_no_slot_line_and_usage() {
    const std::string line = nexus::reserve::no_slot_message(3, 8, 2, 0);
    CHECK(line ==
          "no slot: the run asked for 3 of this host's 8 slots, 2 were free after waiting 0 s; "
          "the command did not run. Try again later, or give waitSeconds to wait longer");
    char arg0[] = "nexus-reserve";
    char arg1[] = "nope";
    char* argv[] = {arg0, arg1, nullptr};
    std::string out;
    std::string err;
    CHECK(nexus::reserve::mcp_main(2, argv, "", out, err) == 2);
    CHECK(err.find("mcp-call") != std::string::npos);
    char w0[] = "nexus-reserve";
    char w1[] = "--watch";
    char w2[] = "nope";
    char w3[] = "1";
    char* wargv[] = {w0, w1, w2, w3};
    int ppid = 0;
    int pgid = 0;
    std::string werr;
    CHECK(nexus::reserve::watch_invocation(4, wargv, ppid, pgid, werr) == 2);
    char bad_ppid[] = "10";
    char bad_pgid[] = "1";
    char* wbad[] = {w0, w1, bad_ppid, bad_pgid};
    CHECK(nexus::reserve::watch_invocation(4, wbad, ppid, pgid, werr) == 2);
    char ok2[] = "10";
    char ok3[] = "2";
    char* okargv[] = {w0, w1, ok2, ok3};
    CHECK(nexus::reserve::watch_invocation(4, okargv, ppid, pgid, werr) == 1);
    CHECK(ppid == 10);
    CHECK(pgid == 2);
}

nexus::reserve::CallStatus invoke(const std::string& ctx, const std::string& raw, std::string& out,
                                  nexus::reserve::Reply& reply, const std::vector<std::string>& extra, Seq& seq) {
    const auto opt = options(seq);
    return nexus::reserve::call(ctx, raw, out, &reply, extra, &opt);
}

void test_invalid_requests_and_ledger() {
    TempDir dir;
    CHECK(!dir.path.empty());
    Seq seq;
    const std::string ctx = dir.path + "/1";
    for (const char* raw : {"{}", "{\"action\":\"acquire\",\"minutes\":121}", "{\"action\":\"renew\"}",
                            "{\"action\":\"acquire\",\"owner\":\"2\"}"})
    {
        std::string out;
        nexus::reserve::Reply reply;
        const auto st = invoke(ctx, raw, out, reply, {}, seq);
        CHECK(!st.ok());
    }
    std::string out;
    nexus::reserve::Reply reply;
    CHECK(!invoke(dir.path + "/alias", "{\"action\":\"status\"}", out, reply, {}, seq).ok());
    CHECK(write_file(dir.path + "/leases.json", "{", 0600));
    CHECK(!invoke(ctx, "{\"action\":\"acquire\"}", out, reply, {}, seq).ok());
}

void test_capacity_authorization() {
    TempDir dir;
    CHECK(!dir.path.empty());
    Seq seq;
    const std::string ctx = dir.path + "/reserve/1";
    const std::string acl = dir.path + "/tool-grants";
    auto set = [&](const std::string& who) {
        std::string out;
        nexus::reserve::Reply reply;
        return invoke(ctx, "{\"action\":\"set\",\"slots\":3}", out, reply, {who}, seq);
    };
    auto denied = set("builder");
    CHECK(!denied.ok());
    const std::string want = "adding the line \"builder reserve.set\" to " + acl;
    CHECK(denied.error.find(want) != std::string::npos);
    CHECK(denied.error.find("nexus_bus_send") != std::string::npos);
    CHECK(write_file(acl, "builder reserve.set\n", 0600));
    CHECK(set("builder").ok());
    CHECK(!set("reader").ok());
    CHECK(write_file(acl, "reader reserve.set\n", 0600));
    CHECK(!set("builder").ok());
    CHECK(::chmod(acl.c_str(), 0666) == 0);
    CHECK(!set("reader").ok());
    std::string out;
    nexus::reserve::Reply reply;
    CHECK(!invoke(ctx, "{\"action\":\"set\",\"slots\":4,\"principal\":\"reader\"}", out, reply, {}, seq).ok());
    const auto status = invoke(ctx, "{\"action\":\"status\"}", out, reply, {}, seq);
    CHECK(status.ok());
    CHECK(reply.capacity == 3);
}

void test_lease_name_and_pool() {
    TempDir dir;
    Seq seq;
    const std::string ctx = dir.path + "/7";
    std::string out;
    nexus::reserve::Reply reply;
    const auto st = invoke(ctx, "{\"action\":\"acquire\"}", out, reply, {}, seq);
    CHECK(st.ok());
    CHECK(reply.held.has_value());
    CHECK(out.find("\"lease\"") != std::string::npos);
    CHECK(out.find("\"token\"") == std::string::npos);
    CHECK(out.find("nova-reserve") != std::string::npos);
    const std::string handle = reply.held->lease;
    out.clear();
    const auto rel = invoke(ctx, std::string("{\"action\":\"release\",\"lease\":\"") + handle + "\"}", out, reply, {}, seq);
    CHECK(rel.ok());
    CHECK(out.find("\"state\":\"released\"") != std::string::npos);
}

void test_run_needs_no_grant() {
    TempDir root;
    TempDir project;
    Seq seq;
    const std::string ctx = root.path + "/reserve/7";
    for (const char* action : {"run", "sandbox"}) {
        std::string body = std::string("{\"action\":\"") + action + "\",\"argv\":[\"true\"]}";
        if (std::string(action) == "run") body = "{\"action\":\"run\",\"argv\":[\"true\"],\"slots\":1}";
        std::string out;
        nexus::reserve::Reply reply;
        const auto st = invoke(ctx, body, out, reply, {"aurora", project.path}, seq);
        if (st.ok()) {
            CHECK(out.find("\"state\":\"finished\"") != std::string::npos);
            CHECK(out.find("\"exit\":0") != std::string::npos);
        } else {
            CHECK(st.error == "packaged sandbox unavailable");
        }
    }
    std::string out;
    nexus::reserve::Reply reply;
    const auto nul = invoke(ctx, "{\"action\":\"run\",\"argv\":[\"true\\u0000arg\"]}", out, reply,
                            {"aurora", project.path}, seq);
    CHECK(!nul.ok());
    CHECK(nul.error == "supply argv for a project job");
}

void test_concurrent_capacity() {
    TempDir dir;
    CHECK(write_file(dir.path + "/capacity", "3\n", 0600));
    Seq seq;
    struct Result {
        std::string ctx;
        nexus::reserve::Reply reply;
        nexus::reserve::CallStatus st;
    };
    std::vector<Result> answers(12);
    std::vector<std::thread> threads;
    for (int i = 1; i <= 12; ++i) {
        threads.emplace_back([&, i] {
            Result r;
            r.ctx = dir.path + "/" + std::to_string(i);
            std::string out;
            r.st = invoke(r.ctx, "{\"action\":\"acquire\"}", out, r.reply, {}, seq);
            answers[static_cast<std::size_t>(i - 1)] = std::move(r);
        });
    }
    for (auto& t : threads) t.join();
    std::vector<Result> held;
    for (const auto& a : answers) {
        CHECK(a.st.ok());
        if (a.reply.state == "held") held.push_back(a);
        else {
            CHECK(a.reply.state == "busy");
            CHECK(!a.reply.held.has_value());
        }
    }
    CHECK(held.size() == 3);
    const std::string other = dir.path + "/50";
    for (std::size_t i = 0; i < held.size(); ++i) {
        const std::string args = std::string("{\"action\":\"release\",\"lease\":\"") + held[i].reply.held->lease + "\"}";
        std::string out;
        nexus::reserve::Reply reply;
        if (i == 0) {
            const auto wrong = invoke(held[1].ctx, args, out, reply, {}, seq);
            CHECK(!wrong.ok());
        }
        const auto none = invoke(other, args, out, reply, {}, seq);
        CHECK(none.ok());
        CHECK(reply.state == "no_lease");
        const auto busy = invoke(other, "{\"action\":\"acquire\",\"exclusive\":true}", out, reply, {}, seq);
        CHECK(busy.ok());
        CHECK(reply.state == "busy");
        const auto released = invoke(held[i].ctx, args, out, reply, {}, seq);
        CHECK(released.ok());
        CHECK(reply.state == "released");
    }
    std::string out;
    nexus::reserve::Reply reply;
    const auto excl = invoke(other, "{\"action\":\"acquire\",\"exclusive\":true}", out, reply, {}, seq);
    CHECK(excl.ok());
    CHECK(reply.held.has_value());
    CHECK(reply.held->exclusive);
    CHECK(reply.available == 0);
    const std::string handle = reply.held->lease;
    const std::int64_t until = reply.held->until;
    const auto blocked = invoke(held[0].ctx, "{\"action\":\"acquire\"}", out, reply, {}, seq);
    CHECK(blocked.ok());
    CHECK(reply.state == "busy");
    const auto renewed = invoke(other, std::string("{\"action\":\"renew\",\"lease\":\"") + handle + "\",\"minutes\":120}", out, reply, {}, seq);
    CHECK(renewed.ok());
    CHECK(reply.held.has_value());
    CHECK(reply.held->lease == handle);
    CHECK(reply.held->until > until);
}

void test_remove_tree_no_symlink_follow() {
    TempDir outside;
    const std::string sentinel = outside.path + "/keep.txt";
    CHECK(write_file(sentinel, "untouched\n", 0600));

    TempDir target;
    const std::string nested = target.path + "/sub/deep";
    CHECK(::mkdir((target.path + "/sub").c_str(), 0700) == 0);
    CHECK(::mkdir(nested.c_str(), 0700) == 0);
    CHECK(write_file(nested + "/file.txt", "bye\n", 0600));
    CHECK(::symlink(outside.path.c_str(), (nested + "/escape").c_str()) == 0);

    nexus::reserve::remove_tree(target.path);

    struct stat st {};
    CHECK(::lstat(target.path.c_str(), &st) != 0);
    CHECK(::stat(outside.path.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(::stat(sentinel.c_str(), &st) == 0 && S_ISREG(st.st_mode));

    // Refusal when root itself is a symlink to an outside directory.
    TempDir holder;
    const std::string root_link = holder.path + "/root_link";
    CHECK(::symlink(outside.path.c_str(), root_link.c_str()) == 0);
    nexus::reserve::remove_tree(root_link);
    CHECK(::lstat(root_link.c_str(), &st) == 0 && S_ISLNK(st.st_mode));
    CHECK(::stat(sentinel.c_str(), &st) == 0 && S_ISREG(st.st_mode));
}

}  // namespace

int main() {
    test_expiry_and_stale_token();
    test_slots_are_the_number_to_take();
    test_ledger_keeps_the_model();
    test_watch();
    test_no_slot_line_and_usage();
    test_invalid_requests_and_ledger();
    test_capacity_authorization();
    test_lease_name_and_pool();
    test_run_needs_no_grant();
    test_concurrent_capacity();
    test_remove_tree_no_symlink_follow();
    if (g_fails != 0) {
        std::fprintf(stderr, "%d failed, %d passed\n", g_fails, g_passes);
        return 1;
    }
    std::printf("ok %d\n", g_passes);
    return 0;
}
