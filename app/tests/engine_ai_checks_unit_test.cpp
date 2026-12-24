// What stops an AI from running (app/engine/ai_checks.h), over made-up files: v1's order (src/server/ai_health.cpp
// before()), each cause by its code, nothing opened where macOS privacy has no grant, and no Ready without proof.
#include "app/engine/ai_checks.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>

namespace {

using namespace nexus::app::engine;
using nexus::app::sync::AiReadiness;
using nexus::app::sync::AiVerdict;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "AI CHECKS FAILED: %s\n", what);
    std::exit(1);
}

struct Files final : AiFileLook {
    std::map<std::string, int> dirs;
    std::map<std::string, int> programs;
    std::map<std::string, AiPlace> places;
    AiGrant grant = AiGrant::Granted;
    bool is_mac = false;
    std::set<std::string> opened;

    int listable(const std::string& dir) override {
        opened.insert(dir);
        const auto it = dirs.find(dir);
        return it == dirs.end() ? ENOENT : it->second;
    }
    int executable(const std::string& path) override {
        const auto it = programs.find(path);
        return it == programs.end() ? ENOENT : it->second;
    }
    AiPlace place(const std::string& path) override {
        const auto it = places.find(path);
        return it == places.end() ? AiPlace::Ordinary : it->second;
    }
    AiGrant privacy(const std::string&, AiPlace) override { return grant; }
    bool mac() const override { return is_mac; }
};

#if defined(_WIN32)
const std::string kRoot = "C:/work/";
#else
const std::string kRoot = "/work/";
#endif

AiSubject good() {
    AiSubject s;
    s.name = "ada";
    s.harness = "claude";
    s.binary = kRoot + "bin/claude";
    s.account = "work";
    s.cwd = kRoot + "ada";
    s.proven = true;
    return s;
}

Files files() {
    Files f;
    f.dirs[kRoot + "ada"] = 0;
    f.programs[kRoot + "bin/claude"] = 0;
    return f;
}

void stopped(const AiSubject& s, Files f, const char* by, const char* error = "") {
    const AiVerdict v = check_ai(s, f);
    if (v.state != AiReadiness::NotReady || v.cause.check != by || v.cause.error != error) {
        std::fprintf(stderr, "AI CHECKS FAILED: wanted %s %s, got %d %s %s\n", by, error, static_cast<int>(v.state),
                     v.cause.check.c_str(), v.cause.error.c_str());
        std::exit(1);
    }
}

}  // namespace

int main() {
    {
        Files f = files();
        check(check_ai(good(), f).state == AiReadiness::Ready, "nothing in the way and it answered: ready");
        AiSubject s = good();
        s.proven = false;
        const AiVerdict v = check_ai(s, f);
        check(v.state == AiReadiness::Unknown && v.cause.check == "unproven", "never ready on a guess");
    }
    // Each cause, with every later one there too, so that the order is v1's.
    AiSubject s = good();
    s.signed_in = false;
    stopped(s, files(), "sign_in");
    s.unreachable = true;
    stopped(s, files(), "network");
    {
        AiSubject out = s;
        out.credits_out = true;
        Files f = files();
        check(check_ai(out, f).state == AiReadiness::Ready, "out of credits is no break, nor a lost login");
    }
    Files f = files();
    f.dirs[kRoot + "ada"] = EACCES;
    stopped(s, f, "cwd", "EACCES");
    f.dirs.clear();
    stopped(s, f, "cwd", "ENOENT");
    s.cwd = "ada";
    stopped(s, f, "home_path");
    f.programs[kRoot + "bin/claude"] = EACCES;
    stopped(s, f, "harness", "EACCES");
    f.programs.clear();
    stopped(s, f, "harness", "ENOENT");
    s.binary.clear();
    stopped(s, f, "driver");
    s.account.clear();
    stopped(s, f, "account");
    s.here = false;
    s.machine = "attic";
    stopped(s, f, "machine");
    check(check_ai(s, f).cause.machine == "attic", "the machine it is on");

    // macOS privacy: with no grant the directory is not opened; with one it is.
    {
        Files m = files();
        m.is_mac = true;
        m.places[kRoot + "ada"] = AiPlace::OtherVolume;
        m.grant = AiGrant::Unasked;
        const AiVerdict v = check_ai(good(), m);
        check(v.cause.check == "cwd" && !v.cause.opened && v.cause.place == "other" && m.opened.empty(),
              "a guarded directory with no grant is never opened");
        m.grant = AiGrant::Granted;
        check(check_ai(good(), m).state == AiReadiness::Ready, "with the grant it is looked at as any other");
        AiSubject reads = good();
        reads.reads = {kRoot + "old"};
        m.places[kRoot + "old"] = AiPlace::ProtectedFolder;
        m.grant = AiGrant::Refused;
        m.places.erase(kRoot + "ada");
        check(check_ai(reads, m).cause.path == kRoot + "old", "a directory it only reads is guarded too");
    }
    // Every fact but the proof moves the fingerprint.
    const std::string print = ai_subject_fingerprint(good());
    AiSubject other = good();
    other.proven = false;
    check(ai_subject_fingerprint(other) == print, "the proof is not a fact of the subject");
    for (int i = 0; i < 9; ++i) {
        AiSubject c = good();
        if (i == 0) c.harness = "codex";
        if (i == 1) c.binary += "2";
        if (i == 2) c.account = "spare";
        if (i == 3) c.signed_in = false;
        if (i == 4) c.credits_out = true;
        if (i == 5) c.unreachable = true;
        if (i == 6) c.cwd += "2";
        if (i == 7) c.here = false;
        if (i == 8) c.reads = {"x"};
        check(ai_subject_fingerprint(c) != print, "a changed fact changes the fingerprint");
    }
    std::printf("ai checks: passed\n");
    return 0;
}
