// The trace walk of models/migration/DriversFormat.tla: `drivers_walk <seed> <steps> [--fault blind] <out.tla>`.
//
// Two builds are placed under a server directory of its own beside <out.tla>: build 1 states no launcher format (every
// build before the one program's launcher), build 2 is this one's. The walk then takes random steps through the real
// verbs (src/server/builds.cpp): `builds current <b>`, install's check then `current` (checkSwitch), `builds back`, and
// writes of <dir>/drivers by setup or by hand (the Python launcher's lines, a native line, a JSON primary line, no
// file). After each step it reads what the disk holds: the build `current` and `previous` point at, and what the
// drivers file needs of a build (build_manifest.h launcherNeeds on the file as it is). Each step is written as a
// record of DriversFormatTraceData.tla; a refused switch as a refused_* record, which the model must have refused too.
//
// --fault blind takes Fault::BlindLauncher (a switch that does not read the file): the walk must then make at least
// one switch the model refuses, and DriversFormatTrace.tla must reject the trace.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "server/builds.h"

namespace fs = std::filesystem;
using namespace nexus::server::builds;

namespace {

[[noreturn]] void die(const std::string& why) {
    std::fprintf(stderr, "drivers_walk: %s\n", why.c_str());
    std::exit(1);
}

void writeFile(const fs::path& p, const std::string& text, bool exec = false) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) die("cannot write " + p.string());
    fs::permissions(p, exec ? fs::perms(0755) : fs::perms(0644));
}

// Removes a walk's directory: the builds `place` made are read-only, so each directory is made writable first.
void removeTree(const fs::path& p) {
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(p, ec))) return;
    for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
        if (it->is_directory(ec) && !it->is_symlink(ec))
            fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
    fs::permissions(p, fs::perms::owner_all, fs::perm_options::add, ec);
    fs::remove_all(p, ec);
    if (ec) die("cannot remove " + p.string() + ": " + ec.message());
}

std::string readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct Record {
    std::string op;
    int b = 0;
    int cur = 0;
    int prev = 0;
    int drivers = 1;
};

class Walk {
public:
    Walk(const fs::path& root, bool blind) : root_(root), server_((root / "server").string()) {
        options_.fault = blind ? Fault::BlindLauncher : Fault::None;
    }

    void setUp() {
        removeTree(root_);
        fs::create_directories(root_);
        std::string older;
        std::istringstream in(thisBuildFormats());
        for (std::string line; std::getline(in, line);)
            if (line.rfind(std::string("format ") + kLauncherFormat + " ", 0) != 0) older += line + "\n";
        if (older == thisBuildFormats()) die("this build states no launcher format");
        hash_[1] = place("old", older);
        hash_[2] = place("new", thisBuildFormats());
    }

    // The pointer and the drivers file as the disk has them.
    Record observe(const std::string& op, int b) const {
        Record r{op, b, 0, 0, 1};
        std::error_code ec;
        const fs::path active = fs::path(server_) / "builds" / "active";
        if (fs::is_symlink(fs::symlink_status(active, ec))) {
            std::string c, p;
            if (!readPairName(fs::read_symlink(active).string(), &c, &p)) die("the pointer does not read");
            r.cur = index(c);
            r.prev = index(p);
        }
        const fs::path drivers = fs::path(server_) / "drivers";
        if (fs::exists(drivers, ec))
            for (const LauncherLine& l : launcherNeeds(readAll(drivers)))
                if (static_cast<int>(l.needs) > r.drivers) r.drivers = static_cast<int>(l.needs);
        return r;
    }

    int verb(const std::vector<std::string>& args) {
        Result r;
        return command(server_, args, options_, r);
    }

    // `builds current <b>` (or install: its check, then current). Ok, or refused.
    bool current(int b, bool install) {
        if (install) {
            Builds builds(server_, options_);
            Result r;
            const int code = builds.checkSwitch(hash_[b], r);
            if (code == kExitRefused) return false;
            if (code != kExitOk) die("install's check of build " + std::to_string(b) + " failed: " + joined(r));
        }
        const int code = verb({"current", hash_[b]});
        if (code == kExitRefused) return false;
        if (code != kExitOk) die("current " + std::to_string(b) + " exited " + std::to_string(code));
        return true;
    }

    bool back() {
        const int code = verb({"back"});
        if (code == kExitRefused) return false;
        if (code != kExitOk) die("back exited " + std::to_string(code));
        return true;
    }

    // The drivers file as setup or the person writes it, needing `n` of a build (variant picks the text).
    void write(int n, unsigned variant) {
        const fs::path drivers = fs::path(server_) / "drivers";
        const std::string py = server_ + "/venv/bin/python -I -m nexus_policy";
        const std::string native = server_ + "/current/bin/nexus-server launch";
        if (n == 1) {
            if (variant % 3 == 0) {
                std::error_code ec;
                fs::remove(drivers, ec);
            } else {
                writeFile(drivers, "primary claude main /w\ndriver claude " + py +
                                       " ai-driver /p {ai} {harness} /n /m.js\n");
            }
        } else if (variant % 2 == 0) {
            writeFile(drivers, "driver claude " + py + " ai-driver /p {ai} {harness} /n /m.js\n# " + native +
                                   " (a comment)\ndriver codex " + native + " ai-driver /p {ai} {harness} /py\n");
        } else {
            writeFile(drivers, "primary claude main /w\nprimary-driver claude [\"" + server_ +
                                   "/current/bin/nexus-server\",\"launch\",\"primary-driver\",\"claude\",\"/n\"]\n");
        }
    }

private:
    static std::string joined(const Result& r) {
        std::string s;
        for (const std::string& l : r.err) s += l + "; ";
        return s;
    }

    std::string place(const std::string& name, const std::string& formats) {
        const fs::path t = root_ / "src" / name;
        writeFile(t / "bin" / "nexus-server", "#!/bin/sh\necho " + name + "\n", true);
        writeFile(t / "drivers" / "claude" / "main.js", name + "\n");
        writeFile(t / "drivers" / "claude" / "package.json", "{}\n");
        fs::create_symlink("claude/main.js", t / "drivers" / "main.js");
        writeFile(t / "formats", formats);
        std::string h;
        if (!hashTree(t.string(), &h).is_ok()) die("cannot hash " + t.string());
        const fs::path ev = root_ / "ev" / name;
        writeFile(ev, evidenceText(Evidence{h, "pass", "drivers_walk"}));
        if (verb({"place", t.string(), "--evidence", ev.string()}) != kExitOk) die("cannot place " + name);
        return h;
    }

    int index(const std::string& h) const {
        if (h.empty()) return 0;
        for (int b = 1; b <= 2; ++b)
            if (h == hash_[b]) return b;
        die("the pointer names a build the walk did not place: " + h);
    }

    fs::path root_;
    std::string server_;
    Options options_;
    std::string hash_[3];
};

std::string tla(const std::vector<Record>& trace) {
    std::string s = "---------------------- MODULE DriversFormatTraceData ----------------------\n"
                    "\\* Written by tests/server/drivers_walk.cpp: one record per step of the real verbs.\n"
                    "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& r = trace[i];
        s += "  [op |-> \"" + r.op + "\", b |-> " + std::to_string(r.b) + ", cur |-> " + std::to_string(r.cur) +
             ", prev |-> " + std::to_string(r.prev) + ", drivers |-> " + std::to_string(r.drivers) + "]" +
             (i + 1 < trace.size() ? ",\n" : "\n");
    }
    return s + ">>\n=============================================================================\n";
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    bool blind = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--fault") {
            if (i + 1 >= args.size() || args[i + 1] != "blind") die("--fault takes blind");
            blind = true;
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
            break;
        }
    }
    if (args.size() != 3) die("usage: drivers_walk <seed> <steps> [--fault blind] <out.tla>");
    const unsigned seed = static_cast<unsigned>(std::strtoul(args[0].c_str(), nullptr, 10));
    const int steps = std::atoi(args[1].c_str());
    const fs::path out = fs::absolute(args[2]);
    Walk w(out.parent_path() / "drivers-walk", blind);
    w.setUp();
    std::mt19937 rng(seed);
    // The start: one build made current, none before it, no drivers file.
    const int first = 1 + static_cast<int>(rng() % 2);
    if (!w.current(first, false)) die("the first current was refused");
    std::vector<Record> trace{w.observe("init", 0)};
    int diverged = 0;
    for (int k = 0; k < steps; ++k) {
        const Record now = trace.back();
        const unsigned pick = rng() % 10;
        if (pick < 3) {
            const int b = now.cur == 1 ? 2 : 1;
            const bool ok = w.current(b, false);
            trace.push_back(w.observe(ok ? "current" : "refused_current", b));
            if (ok && now.drivers > b) ++diverged;
        } else if (pick < 5) {
            const int b = now.cur == 1 ? 2 : 1;
            const bool ok = w.current(b, true);
            trace.push_back(w.observe(ok ? "install" : "refused_install", b));
            if (ok && now.drivers > b) ++diverged;
        } else if (pick < 7) {
            const bool ok = w.back();
            trace.push_back(w.observe(ok ? "back" : "refused_back", now.prev));
            if (ok && now.drivers > now.prev) ++diverged;
        } else {
            // Setup writes for the build current; the person moves lines back to the Python launcher.
            const int n = now.drivers == 1 ? 2 : 1;
            if (n == 2 && now.cur != 2) continue;
            w.write(n, rng());
            trace.push_back(w.observe("write", 0));
        }
    }
    if (blind && diverged == 0) die("the blind walk never switched to a build that cannot start the file");
    writeFile(out, tla(trace));
    removeTree(out.parent_path() / "drivers-walk");
    std::printf("drivers_walk: %zu records%s\n", trace.size(),
                blind ? (", " + std::to_string(diverged) + " switches the model refuses").c_str() : "");
    return 0;
}
