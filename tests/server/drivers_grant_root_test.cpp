// A walled AI is started only while each directory its wall grants it to write is the directory itself
// (src/policy/host.h grantRootsRefusal, src/server/drivers.cpp ownTemp): its own directory, its memory directory and
// its temporary directory. One that is a link, or was moved away with a link left at its name, is never resolved and
// granted as what it names, and nothing stands in for it: no driver is started, and the session says which directory
// and why. Through Drivers itself: the start a prompt causes, as far as the process it would spawn.
//
// The store on store::MemFs, the driver a fake process behind Drivers::Host, the time a constant. The directories and
// links are real ones, in a directory of the test's own, which is also its TMPDIR.

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "policy/host.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::server;
namespace fs = std::filesystem;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr Millis kNow = 5000;
constexpr Millis kFar = 1000000000;

// A driver that is never run: each spawn is counted, with what it was given.
class FakeHost : public Drivers::Host {
public:
    int spawns = 0;
    std::vector<std::string> argv, env;

    pid_t spawn(const std::vector<std::string>& a, int* in, int* out, std::string* why) override {
        return spawn(a, {}, in, out, why);
    }
    pid_t spawn(const std::vector<std::string>& a, const std::vector<std::string>& e, int* in, int* out,
        std::string*) override {
        ++spawns;
        argv = a;
        env = e;
        *in = 10;
        *out = 11;
        return 100;
    }
    ssize_t write(int, const char*, std::size_t size, int* err) override {
        *err = 0;
        return static_cast<ssize_t>(size);
    }
    ssize_t read(int, char*, std::size_t, int* err) override {
        *err = EAGAIN;
        return -1;
    }
    void close(int) override {}
    void killGroup(pid_t, int) override {}
    bool exited(pid_t) override { return false; }
    std::string reap(pid_t) override { return "exited with status 0"; }
};

// One server with one AI, ada, working in `cwd` with HOME `home`, sent one prompt: what its start did.
struct Start {
    store::MemFs mem;
    FakeHost host;
    DurableStore store;
    std::vector<std::string> logged;
    std::unique_ptr<Drivers> drivers;
    std::unique_ptr<sync::Hub> hub;
    sync::SessionId id = 0;

    // `otherMemory`: a second AI, bo, in ais.json with that directory as its memory (none: bo is not there).
    Start(const std::string& cwd, const std::string& home, const std::string& otherMemory = {}) {
        std::string why;
        CHECK(store.open(mem, "/store", &why));
        Drivers::Options o;
        o.table = "/drivers";
        o.home = home;
        o.timing = Timing{kFar, kFar, kFar, kFar};
        o.clock = [] { return kNow; };
        o.machine = "box";
        o.host = &host;
        o.readTable = [cwd](std::string* text, std::string*) {
            *text = "driver claude /fake/driver\nai ada claude " + cwd + "\n";
            return true;
        };
        o.quiet = true;
        o.logged = [this](const std::string& line) { logged.push_back(line); };
        drivers = std::make_unique<Drivers>(store, std::move(o));
        hub = std::make_unique<sync::Hub>(store, sync::Limits{}, drivers.get());
        drivers->attach(*hub);
        hub->probeSignInWith([](const accounts::Account&) { return true; });
        accounts::Registry reg;
        reg.accounts.push_back(accounts::Account{"one", "claude"});
        reg.ais.push_back(accounts::AI{"ada", {"one"}, "one"});
        if (!otherMemory.empty()) {
            accounts::AI bo{"bo", {"one"}, "one"};
            bo.memory = otherMemory;
            reg.ais.push_back(bo);
        }
        hub->useAccounts(reg, nullptr);
        hub->adoptDefaults();
        hub->reportSignedIn("one", true);
        CHECK(drivers->start(kNow));
        bool changed = false;
        sync::Action ensure;
        ensure.num = 1;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(hub->apply(ensure, &why, "window"));
        CHECK(drivers->serve(kNow, &changed));
        CHECK(store.ids().size() == 1);
        if (store.ids().empty()) return;
        id = store.ids()[0];
        sync::Action send;
        send.num = 2;
        send.kind = sync::ActionKind::Send;
        send.session = id;
        send.text = "a prompt";
        CHECK(hub->apply(send, &why, "window"));
        for (int pass = 0; pass < 4; ++pass) CHECK(drivers->serve(kNow, &changed));
    }

    bool said(const std::string& what) const {
        return std::any_of(logged.begin(), logged.end(), [&](const std::string& l) { return l.find(what) != std::string::npos; });
    }
    // What the session is told: its failure, as the server words it for the person.
    bool shown(const std::string& what) const { return said("failure (session broken): ada's driver " + what); }
    std::string value(const std::string& name) const {
        for (const std::string& e : host.env)
            if (e.rfind(name + "=", 0) == 0) return e.substr(name.size() + 1);
        return "<none>";
    }
    std::string all() const {
        std::string out;
        for (const std::string& l : logged) out += l + "\n";
        return out;
    }
};

void aWalledAIStartsOnlyInDirectoriesThatAreThemselves() {
    char tmpl[] = "/tmp/nexus-grant-root-start-XXXXXX";
    if (mkdtemp(tmpl) == nullptr) {
        CHECK(false && "a temporary directory");
        return;
    }
    const std::string base = fs::canonical(tmpl).string();
    const std::string home = base + "/home", work = base + "/work", ada = work + "/ada", tmp = base + "/tmp";
    const std::string elsewhere = base + "/person";
    for (const std::string& d : {home, ada, tmp, elsewhere, base + "/held"}) fs::create_directories(d);
    const char* was = std::getenv("TMPDIR");
    const std::string saved = was ? was : "";
    ::setenv("TMPDIR", tmp.c_str(), 1);
    const std::string own = policy::aiTemp(tmp, ada);

    // Its directories are themselves: it starts, with a temporary directory of its own made for it and named as its
    // TMPDIR, and its wall writes that and its own directory.
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 1);
        const auto named = std::find(s.host.argv.begin(), s.host.argv.end(), "--memory-dir");
        CHECK(named != s.host.argv.end() && named + 1 != s.host.argv.end() && *(named + 1) == home + "/.nexus/server/ais/ada/memory");
        CHECK(s.value("TMPDIR") == own);
        CHECK(fs::is_directory(fs::symlink_status(own)));
        const std::string write = ":" + s.value(policy::kWallWriteVariable) + ":";
        CHECK(write.find(":" + ada + ":") != std::string::npos && write.find(":" + own + ":") != std::string::npos);
        CHECK(write.find(":" + tmp + ":") == std::string::npos);
        if (s.host.spawns != 1) std::fprintf(stderr, "%s", s.all().c_str());
    }

    // Every AI's memory directory is one an AI writes: the list handed on (NEXUS_AI_WRITERS) names another AI's, the
    // one ais.json gives it and nexus's own place for this AI's, so no layer grants a configured directory inside one.
    {
        const std::string boMemory = base + "/bo-memory";
        fs::create_directories(boMemory);
        Start s(ada, home, boMemory);
        CHECK(s.host.spawns == 1);
        const std::string writers = ":" + s.value(policy::kAIWritersVariable) + ":";
        CHECK(writers.find(":" + boMemory + ":") != std::string::npos);
        CHECK(writers.find(":" + home + "/.nexus/server/ais/ada/memory:") != std::string::npos);
        if (writers.find(":" + boMemory + ":") == std::string::npos) std::fprintf(stderr, "%s\n", writers.c_str());
    }

    // Its temporary directory opened to other users to read and enter (mode 0755): made private again, and it starts.
    fs::permissions(own, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read |
        fs::perms::others_exec);
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 1);
        CHECK(s.value("TMPDIR") == own);
        CHECK((fs::status(own).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
        if (s.host.spawns != 1) std::fprintf(stderr, "%s", s.all().c_str());
    }

    // Opened to other users to write in (mode 0775): not started, for the person to remove it.
    fs::permissions(own, fs::perms::owner_all | fs::perms::group_all | fs::perms::others_read | fs::perms::others_exec);
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 0);
        CHECK(s.said("it has no temporary directory of its own: " + own + " can be written by other users."));
    }
    fs::permissions(own, fs::perms::owner_all);

    // Its temporary directory moved away and a link left at its name: not started, and never left to the server's own
    // temporary directory.
    fs::rename(own, base + "/held/tmp");
    fs::create_directory_symlink(elsewhere, own);
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 0);
        CHECK(s.said("the driver was not started: it has no temporary directory of its own: " + own + " is a symbolic link."));
        CHECK(s.shown("could not be started: it has no temporary directory of its own: " + own + " is a symbolic link. nexus makes that "
            "directory for the AI alone, and an AI that is not the admin is given no other: remove what stands at that name, or "
            "correct the server's TMPDIR, and start it again"));
        if (s.host.spawns != 0 || !s.shown("could not be started")) std::fprintf(stderr, "%s", s.all().c_str());
    }
    fs::remove(own);
    { std::FILE* f = std::fopen(own.c_str(), "w"); if (f) std::fclose(f); }
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 0);
        CHECK(s.said("it has no temporary directory of its own: " + own + " is not a directory."));
    }
    fs::remove(own);

    // Its memory directory (nexus's own place for it under HOME) replaced by a link: not started.
    const std::string memory = home + "/.nexus/server/ais/ada/memory";
    fs::create_directories(home + "/.nexus/server/ais/ada");
    fs::create_directory_symlink(elsewhere, memory);
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 0);
        CHECK(s.shown("could not be started: its memory directory, " + memory + ", is a symbolic link (to " + elsewhere + "). The wall "
            "grants a directory only as itself, owned by the person nexus runs as, and never what a link names"));
        if (s.host.spawns != 0) std::fprintf(stderr, "%s", s.all().c_str());
    }
    fs::remove(memory);

    // Its own directory moved away and a link left at its name: not started.
    fs::rename(ada, base + "/held/ada");
    fs::create_directory_symlink(elsewhere, ada);
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 0);
        CHECK(s.said("the driver was not started: its directory, " + ada + ", is a symbolic link (to " + elsewhere + ")."));
        CHECK(s.shown("could not be started: its directory, " + ada + ", is a symbolic link (to " + elsewhere + "). The wall grants a "
            "directory only as itself, owned by the person nexus runs as, and never what a link names: put the directory itself at "
            "that name, or name the real directory as its \"dir\" in ais.json, and start it again"));
        if (s.host.spawns != 0 || !s.shown("could not be started")) std::fprintf(stderr, "%s", s.all().c_str());
    }
    // Put back, it starts again.
    fs::remove(ada);
    fs::rename(base + "/held/ada", ada);
    {
        Start s(ada, home);
        CHECK(s.host.spawns == 1);
    }

    if (was == nullptr) ::unsetenv("TMPDIR");
    else ::setenv("TMPDIR", saved.c_str(), 1);
    std::error_code ec;
    fs::remove_all(base, ec);
}

} // namespace

int main() {
    aWalledAIStartsOnlyInDirectoriesThatAreThemselves();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("drivers_grant_root_test: ok\n");
    return 0;
}
