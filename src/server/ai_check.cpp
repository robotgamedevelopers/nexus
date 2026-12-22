#include "server/ai_check.h"

#include <poll.h>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "server/builds.h"
#include "server/credits_book.h"
#include "server/signin_runner.h"

namespace nexus::server::health {

namespace {

// Milliseconds on the steady clock: the probes' deadlines.
Millis steadyNow() {
    return static_cast<Millis>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string textOf(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream all;
    all << in.rdbuf();
    return all.str();
}

std::uint64_t wallNowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string thisHostName() {
    char name[256] = {};
    if (::gethostname(name, sizeof name - 1) != 0) return std::string();
    return std::string(name);
}

} // namespace

Helper helperOfProgram(const std::string& self, const std::string& digest) {
    Helper helper;
    helper.path = builds::helperOfBuild(helperDirOf(self), digest, &helper.refused, "this program was built with");
    if (!helper.path.empty()) helper.refused.clear();
    return helper;
}

bool readCheckFiles(const CheckPlace& place, const ServerSettings& settings, const std::string& drivers,
                    accounts::Registry* registry, CheckFiles* out, std::string* why) {
    const std::string configDir = place.dir + "/nexus-config";
    const accounts::Read a = accounts::readAccounts(textOf(configDir + "/accounts.json"), configDir + "/accounts.json",
                                                    registry);
    const accounts::Read f = accounts::readAIs(textOf(configDir + "/ais.json"), configDir + "/ais.json", registry);
    if (!a.ok || !f.ok) {
        for (const std::string& e : a.errors) std::fprintf(stderr, "nexus-server: %s\n", e.c_str());
        for (const std::string& e : f.errors) std::fprintf(stderr, "nexus-server: %s\n", e.c_str());
        *why = "the accounts and AIs in " + configDir + " do not read (above); `nexus-server config check` says more";
        return false;
    }
    CheckFiles& c = *out;
    c.registry = registry;
    c.serverDir = place.dir;
    c.home = place.home;
    c.driversPath = place.drivers;
    c.drivers = drivers;
    for (const accounts::Account& account : registry->accounts) {
        if (accountSignedIn(account, place.home, place.accounts, wallNowMs())) c.signedIn.insert(account.name);
    }
    c.hostName = thisHostName();
    c.machine = serverMachine(settings.machine, c.hostName);
    // The accounts out of credits as the server last wrote them (server/credits_book.h), as its health check takes them.
    c.outUntil = loadCreditsBook(place.dir + "/credits", wallNowMs() / 1000).entries();
    const char* path = std::getenv("PATH");
    c.authClaude = settings.claude.empty() ? claudeOnPath(path ? path : "/usr/bin:/bin") : settings.claude;
    return true;
}

bool canaryAt(const CheckPlace& place, const ServerSettings& settings, const std::string& build,
              std::vector<install::AIReady>* ais, std::string* why, FileLook* look) {
    ais->clear();
    struct stat st{};
    if (::stat(place.drivers.c_str(), &st) != 0) {
        *why = "no drivers file at " + place.drivers;
        return false;
    }
    accounts::Registry registry;
    CheckFiles files;
    if (!readCheckFiles(place, settings, textOf(place.drivers), &registry, &files, why)) return false;
    return canaryOfBuild(files, build, ais, why, look);
}

std::vector<Row> runCheck(const CheckFiles& files, const std::string& self, const Helper& helper, bool startNothing,
                          bool deep, FileLook* look) {
    FileLook& fileLook = look != nullptr ? *look : realFiles();
    std::vector<Row> rows;
    World world;
    world.registry = files.registry;
    world.tablePath = files.driversPath;
    world.table = parseDriverTable(files.drivers, files.home);
    world.signedIn = files.signedIn;
    world.machine = files.machine;
    world.hostName = files.hostName;
    world.home = files.home;
    world.outUntil = files.outUntil;
    world.verifiedHelper = helper.path;
    world.verifiedHelperRefused = helper.refused;
    world.authClaude = files.authClaude;
    const std::vector<Subject> subjects = health::subjects(world);
    std::map<std::string, Verdict> verdicts;
    Probes probes(posixProbes());
    std::uint64_t generation = 0;
    for (const Subject& s : subjects) {
        if (auto v = before(s, fileLook, files.home, files.driversPath, self)) {
            verdicts[s.name] = *v;
        } else if (startNothing) {
            verdicts[s.name] = Verdict{sync::Readiness::Unknown, "passed every check that starts nothing; its "
                "driver was not started (--static)", "Run `nexus-server check-ais` without --static to start it.",
                "static"};
        } else {
            // A person asked (check-ais): the check goes as far as the provider. An install's canary never.
            probes.start(Ticket{s.name, ++generation, deep}, probeArgv(s, deep), steadyNow());
        }
    }
    while (probes.running() > 0) {
        std::vector<pollfd> fds = probes.fds();
        const int wait = probes.waitMs(steadyNow());
        ::poll(fds.data(), static_cast<nfds_t>(fds.size()), wait < 0 ? 100 : wait);
        for (Probes::Done& d : probes.serve(steadyNow())) {
            const auto s = std::find_if(subjects.begin(), subjects.end(), [&](const auto& x) { return x.name == d.ticket.ai; });
            if (s != subjects.end()) verdicts[s->name] = judge(*s, d.result, fileLook, files.home, self);
        }
    }
    for (const Subject& s : subjects) {
        const Verdict& v = verdicts[s.name];
        rows.push_back(Row{s.name, s.harness, v.state == sync::Readiness::Unknown && v.check == "static" ?
            "unchecked" : stateWord(v.state), v.state == sync::Readiness::Ready && s.admin ? kAdminNote :
            v.reason, v.fix, v.check});
    }
    return rows;
}

bool canaryOfBuild(const CheckFiles& files, const std::string& build, std::vector<install::AIReady>* ais,
                   std::string* why, FileLook* look) {
    ais->clear();
    if (files.registry == nullptr) {
        *why = "the canary was given no accounts and AIs to check";
        return false;
    }
    // Each driver line names the build through the stable link (<dir>/current/...): pinned to the build checked, so
    // its drivers are the ones started, whichever build is current and whatever program runs the install.
    CheckFiles pinned = files;
    pinned.drivers = install::pinDriversToBuild(files.drivers, files.serverDir, build);
    const std::string buildsDir = files.serverDir + "/builds";
    const std::string self = buildsDir + "/" + build + "/bin/nexus-server";
    // The build's own helper, held to its own manifest: the program running the install may be another build's (the
    // target's, run from its stage, checks the build before; the build before's checks the target), and its compiled
    // digest says nothing of this build's helper.
    Helper helper;
    helper.path = builds::helperOfPlacedBuild(buildsDir, build, &helper.refused);
    if (!helper.path.empty()) helper.refused.clear();
    for (const Row& r : runCheck(pinned, self, helper, false, false, look)) {
        // An AI whose check the refused helper kept from running: not ready, and why it was not checked, naming the
        // build (install says so: uncheckedLines).
        ais->push_back(install::AIReady{r.name, r.state == "ready", r.reason,
                                        r.check == "helper" ? helper.refused : std::string()});
    }
    return true;
}

} // namespace nexus::server::health
