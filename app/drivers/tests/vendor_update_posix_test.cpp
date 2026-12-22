// The real file ports of a vendor update (app/drivers/vendor_update_posix.h) on a real filesystem, ported from what
// v1.0.80's src/server/harness_update_posix.cpp does, to vendor_update.h's Ports contract; then update() and recover()
// driven over them with a fake run and canary.
//
// A functional test: files only in a directory it makes in its working directory and removes at the end. The shapes
// are made up: Claude Code's (bin/claude -> versions/<v>, a file), Codex's (bin/codex -> current/bin/codex, current ->
// releases/<v>-<target>, a directory of two files) and a plain file (Antigravity's). No network, no program is run
// (the fake run reads the version a program file holds), no real time, no sleeps.

#include "vendor_update.h"
#include "vendor_update_posix.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace nexus::app::drivers::vendor_update;
namespace fs = std::filesystem;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string root;   // this run's own directory (its real path)

void write(const std::string& path, const std::string& text, fs::perms mode = fs::perms(0755)) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    fs::permissions(path, mode);
}

// The file's text, following links; "" when there is none.
std::string read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void link(const std::string& target, const std::string& at) {
    fs::create_directories(fs::path(at).parent_path());
    fs::create_symlink(target, at);
}

bool there(const std::string& p) {
    struct stat st {};
    return ::lstat(p.c_str(), &st) == 0;
}

bool is_link(const std::string& p) {
    struct stat st {};
    return ::lstat(p.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
}

std::string target_of(const std::string& p) {
    std::error_code ec;
    const fs::path t = fs::read_symlink(p, ec);
    return ec ? std::string() : t.string();
}

ino_t inode(const std::string& p) {
    struct stat st {};
    return ::lstat(p.c_str(), &st) == 0 ? st.st_ino : 0;
}

std::string version_text(const std::string& v) { return v + " (made up)\n"; }

// ---- the shapes ----------------------------------------------------------------------------------------------------

struct Shape {
    std::string program;
    std::string home;
};

// Claude Code's native install: bin/claude names versions/<v> (absolute, as the installer writes it).
Shape claude_shape(const std::string& base, const std::string& v) {
    Shape s{base + "/home/.local/bin/claude", base + "/home"};
    write(base + "/home/.local/share/claude/versions/" + v, version_text(v));
    link(base + "/home/.local/share/claude/versions/" + v, s.program);
    return s;
}

std::string codex_dir(const std::string& base) { return base + "/home/.codex/packages/standalone"; }

// Codex's standalone install: bin/codex names current/bin/codex, and current names a release directory (relative)
// holding two files.
Shape codex_shape(const std::string& base, const std::string& v) {
    Shape s{base + "/home/.local/bin/codex", base + "/home"};
    const std::string rel = codex_dir(base) + "/releases/" + v + "-x86_64-unknown-linux-musl";
    write(rel + "/bin/codex", version_text(v));
    write(rel + "/lib/helper", "helper of " + v + "\n", fs::perms(0644));
    link("releases/" + v + "-x86_64-unknown-linux-musl", codex_dir(base) + "/current");
    link(codex_dir(base) + "/current/bin/codex", s.program);
    return s;
}

// Antigravity's: one plain file, replaced in place by its updater.
Shape plain_shape(const std::string& base, const std::string& v) {
    Shape s{base + "/home/bin/agy", base + "/home"};
    write(s.program, version_text(v));
    return s;
}

// What each fake updater does: as the real ones, a new version beside the old one and a link switched (by a rename),
// or the file replaced (by a rename). `drop_old`: the version before is removed too (Claude and Codex tidy old ones).
void install_claude(const std::string& base, const std::string& from, const std::string& v, bool drop_old) {
    const std::string dir = base + "/home/.local/share/claude/versions/";
    write(dir + v, version_text(v));
    const std::string bin = base + "/home/.local/bin/claude";
    link(dir + v, bin + ".installer");
    fs::rename(bin + ".installer", bin);
    if (drop_old) fs::remove(dir + from);
}

void install_codex(const std::string& base, const std::string& from, const std::string& v, bool drop_old) {
    const std::string rel = codex_dir(base) + "/releases/" + v + "-x86_64-unknown-linux-musl";
    write(rel + "/bin/codex", version_text(v));
    write(rel + "/lib/helper", "helper of " + v + "\n", fs::perms(0644));
    link("releases/" + v + "-x86_64-unknown-linux-musl", codex_dir(base) + "/current.installer");
    fs::rename(codex_dir(base) + "/current.installer", codex_dir(base) + "/current");
    if (drop_old) fs::remove_all(codex_dir(base) + "/releases/" + from + "-x86_64-unknown-linux-musl");
}

void install_plain(const std::string& base, const std::string&, const std::string& v, bool) {
    const std::string bin = base + "/home/bin/agy";
    write(bin + ".installer", version_text(v));
    fs::rename(bin + ".installer", bin);
}

// The real ports, with a fake run (`--version` reads the program file; the install runs `install`) and a fake canary
// (ai1 is not ready on a version in `breaks`; ai2 always is).
struct Fake {
    std::string program;
    std::string latest;
    std::set<std::string> breaks;
    std::function<void(const std::string& v)> install;
    int installs = 0;

    std::string version() const { return version_in(read(program)); }

    Ports ports() {
        Ports p = posix_file_ports();
        p.run = [this](const std::vector<std::string>& argv, int) {
            Run r;
            if (argv.size() == 2 && argv[1] == "--version") {
                const std::string text = read(argv[0]);
                if (text.empty()) r.end = Run::End::NotFound;
                else r.out = text;
                return r;
            }
            ++installs;
            // {program} install {version} (Claude), {program} update (Codex, Antigravity).
            install(argv.size() >= 3 && argv[1] == "install" ? argv[2] : latest);
            return r;
        };
        p.canary = [this](const std::string&, std::vector<Ready>* ais, Note*) {
            const std::string v = version();
            const bool broken = breaks.count(v) != 0;
            *ais = {Ready{"ai1", !broken, broken ? "its tools step failed" : ""}, Ready{"ai2", true, ""}};
            return true;
        };
        return p;
    }
};

// ---- the ports -----------------------------------------------------------------------------------------------------

void test_chain_real_exists() {
    const std::string base = root + "/chain";
    const Shape c = claude_shape(base, "2.1.289");
    const Shape x = codex_shape(base, "0.153.4");
    const Shape a = plain_shape(base, "1.0.4");
    Ports p = posix_file_ports();
    CHECK(!p.run && !p.canary);   // left for the server to wire
    // Claude: one link.
    CHECK((p.chain(c.program) ==
           std::vector<Link>{{c.program, base + "/home/.local/share/claude/versions/2.1.289"}}));
    // Codex: the program's link, then `current` met in the middle of its target, as realpath meets them; the second
    // link's text as it is (relative).
    CHECK((p.chain(x.program) ==
           std::vector<Link>{{x.program, codex_dir(base) + "/current/bin/codex"},
                             {codex_dir(base) + "/current", "releases/0.153.4-x86_64-unknown-linux-musl"}}));
    // A link met in the middle of the path given (not only at its end).
    CHECK((p.chain(codex_dir(base) + "/current/lib/helper") ==
           std::vector<Link>{{codex_dir(base) + "/current", "releases/0.153.4-x86_64-unknown-linux-musl"}}));
    CHECK(p.chain(a.program).empty());
    // A link to a link: both, in order.
    link(c.program, base + "/home/bin/claude-again");
    CHECK((p.chain(base + "/home/bin/claude-again") ==
           std::vector<Link>{{base + "/home/bin/claude-again", c.program},
                             {c.program, base + "/home/.local/share/claude/versions/2.1.289"}}));
    // A loop ends (bounded), and a path through nothing gives the links met before.
    link(base + "/loop-b", base + "/loop-a");
    link(base + "/loop-a", base + "/loop-b");
    CHECK(p.chain(base + "/loop-a").size() == 40);
    CHECK(p.chain(base + "/nothing/here").empty());
    // real: realpath.
    CHECK(p.real(c.program) == base + "/home/.local/share/claude/versions/2.1.289");
    CHECK(p.real(x.program) == codex_dir(base) + "/releases/0.153.4-x86_64-unknown-linux-musl/bin/codex");
    CHECK(p.real(a.program) == a.program);
    CHECK(p.real(base + "/nothing").empty() && p.real(base + "/loop-a").empty());
    // exists: the path itself (a link that names nothing is there).
    link(base + "/gone", base + "/dangling");
    CHECK(p.exists(base + "/dangling") && p.exists(c.program) && !p.exists(base + "/nothing"));
    // entries: the names in a directory; none for none.
    write(base + "/list/a", "a");
    write(base + "/list/b", "b");
    std::vector<std::string> names = p.entries(base + "/list");
    CHECK((std::set<std::string>(names.begin(), names.end()) == std::set<std::string>{"a", "b"}));
    CHECK(p.entries(base + "/nothing").empty());
}

void test_relink() {
    const std::string base = root + "/relink";
    const Shape c = claude_shape(base, "2.1.289");
    const std::string versions = base + "/home/.local/share/claude/versions/";
    write(versions + "2.1.333", version_text("2.1.333"));
    Ports p = posix_file_ports();
    std::string detail;
    // A temporary a stop left (a link naming something else) is replaced, never kept.
    link(base + "/elsewhere", c.program + std::string(kRelinkTemp));
    CHECK(p.relink(c.program, versions + "2.1.333", &detail));
    CHECK(is_link(c.program) && target_of(c.program) == versions + "2.1.333");
    CHECK(!there(c.program + std::string(kRelinkTemp)));
    CHECK(version_in(read(c.program)) == "2.1.333");
    // A relative target is written as given.
    CHECK(p.relink(c.program, "../share/claude/versions/2.1.289", &detail));
    CHECK(target_of(c.program) == "../share/claude/versions/2.1.289" && version_in(read(c.program)) == "2.1.289");
    // In one rename: the new link is put in place by rename(2), never by removing the old entry first. Where the
    // rename cannot be made (the path is a directory holding a file) the old entry is still there, untouched, and no
    // temporary is left: a remove-then-link would have taken the directory.
    write(base + "/home/dir-in-the-way/file", "keep me");
    CHECK(!p.relink(base + "/home/dir-in-the-way", versions + "2.1.333", &detail) && !detail.empty());
    CHECK(read(base + "/home/dir-in-the-way/file") == "keep me");
    CHECK(!there(base + "/home/dir-in-the-way" + std::string(kRelinkTemp)));
    // A link in a directory that does not exist: refused, said.
    detail.clear();
    CHECK(!p.relink(base + "/no/such/dir/link", versions + "2.1.333", &detail) && !detail.empty());
}

void test_keep() {
    const std::string base = root + "/keep";
    const Shape c = claude_shape(base, "2.1.289");
    const Shape x = codex_shape(base, "0.153.4");
    const std::string keep = base + "/keep";
    const std::string unit = base + "/home/.local/share/claude/versions/2.1.289";
    Ports p = posix_file_ports();
    std::string kept, detail;
    // A copy a stop cut short (the temporary name) is replaced, never taken as the copy.
    write(keep + "/2.1.289/2.1.289" + std::string(kKeepTemp), "half a copy");
    CHECK(p.keep(unit, keep + "/2.1.289", "2.1.289", &kept, &detail));
    CHECK(kept == keep + "/2.1.289/2.1.289");
    CHECK(read(kept) == version_text("2.1.289"));
    CHECK(!there(kept + std::string(kKeepTemp)));
    // A file kept on its own is a copy, never a hard link to the file its updater may change in place.
    CHECK(inode(kept) != inode(unit));
    CHECK((fs::status(kept).permissions() & fs::perms::owner_exec) != fs::perms::none);
    // A whole copy there already (only a rename makes one) is it: left as it is.
    write(kept, "kept at a step before");
    std::string again;
    CHECK(p.keep(unit, keep + "/2.1.289", "2.1.289", &again, &detail) && again == kept);
    CHECK(read(kept) == "kept at a step before");
    // A directory (Codex's release): both files, their modes, the copy whole under its name.
    const std::string rel = codex_dir(base) + "/releases/0.153.4-x86_64-unknown-linux-musl";
    CHECK(p.keep(rel, keep + "/0.153.4", "0.153.4-x86_64-unknown-linux-musl", &kept, &detail));
    CHECK(read(kept + "/bin/codex") == version_text("0.153.4") && read(kept + "/lib/helper") == "helper of 0.153.4\n");
    CHECK((fs::status(kept + "/bin/codex").permissions() & fs::perms::owner_exec) != fs::perms::none);
    CHECK(!there(kept + std::string(kKeepTemp)));
    (void)x;
    // Nothing to copy: refused, said, and neither the name nor a temporary is left.
    detail.clear();
    CHECK(!p.keep(base + "/nothing", keep + "/9.9.9", "nothing", &kept, &detail) && !detail.empty());
    CHECK(!there(keep + "/9.9.9/nothing") && !there(keep + "/9.9.9/nothing" + std::string(kKeepTemp)));
    // Not a name: refused.
    CHECK(!p.keep(unit, keep + "/2.1.289", "../escape", &kept, &detail));
    // Each way of copying makes the same copy; bytes are never a hard link.
    for (const CopyHow how : {CopyHow::Best, CopyHow::Links, CopyHow::Bytes}) {
        const std::string to = base + "/copy-" + std::to_string(static_cast<int>(how));
        CHECK(copy_of(rel, to, how, &detail));
        CHECK(read(to + "/bin/codex") == version_text("0.153.4") && read(to + "/lib/helper") == "helper of 0.153.4\n");
        if (how == CopyHow::Bytes) CHECK(inode(to + "/bin/codex") != inode(rel + "/bin/codex"));
        CHECK(!copy_of(rel, to, how, &detail));   // `to` there: refused...
        CHECK(read(to + "/lib/helper") == "helper of 0.153.4\n");   // ...and what was there is not touched
    }
    // A read-only directory is copied whole, and removed whole.
    write(base + "/ro/inside/file", "x", fs::perms(0444));
    fs::permissions(base + "/ro/inside", fs::perms(0555));
    CHECK(copy_of(base + "/ro", base + "/ro-copy", CopyHow::Bytes, &detail) && read(base + "/ro-copy/inside/file") == "x");
    CHECK(remove_tree(base + "/ro-copy") && !there(base + "/ro-copy"));
}

void test_restore_prune() {
    const std::string base = root + "/restore";
    const Shape a = plain_shape(base, "1.0.4");
    const std::string keep = base + "/keep";
    Ports p = posix_file_ports();
    std::string kept, detail;
    CHECK(p.keep(a.program, keep + "/1.0.4", "agy", &kept, &detail));
    write(a.program, version_text("1.0.5"));
    // A file: copied beside, then renamed over it. One holding the old file open still reads the old file (it was
    // replaced, never written in place: a running program is not changed under it).
    const int held = ::open(a.program.c_str(), O_RDONLY);
    CHECK(held >= 0);
    write(a.program + std::string(kBackTemp), "a stop's leftover");
    CHECK(p.restore(kept, a.program, &detail));
    CHECK(read(a.program) == version_text("1.0.4"));
    char buf[64] = {};
    CHECK(::read(held, buf, sizeof buf - 1) > 0 && std::string(buf) == version_text("1.0.5"));
    ::close(held);
    CHECK(!there(a.program + std::string(kBackTemp)));
    CHECK(read(kept) == version_text("1.0.4"));   // the kept copy stays, until prune
    CHECK(inode(kept) != inode(a.program));
    // A directory put back where none is: whole, and the kept copy stays.
    const Shape x = codex_shape(base, "0.153.4");
    const std::string rel = codex_dir(base) + "/releases/0.153.4-x86_64-unknown-linux-musl";
    std::string kept_dir;
    CHECK(p.keep(rel, keep + "/0.153.4", "0.153.4-x86_64-unknown-linux-musl", &kept_dir, &detail));
    fs::remove_all(rel);
    CHECK(p.restore(kept_dir, rel, &detail));
    CHECK(read(rel + "/bin/codex") == version_text("0.153.4") && read(rel + "/lib/helper") == "helper of 0.153.4\n");
    CHECK(read(kept_dir + "/lib/helper") == "helper of 0.153.4\n");
    CHECK(version_in(read(x.program)) == "0.153.4");
    // Never over a directory that holds anything of the person's: refused, it is left as it is, no temporary left.
    write(base + "/person/own", "mine");
    detail.clear();
    CHECK(!p.restore(kept_dir, base + "/person", &detail) && !detail.empty());
    CHECK(read(base + "/person/own") == "mine" && !there(base + "/person" + std::string(kBackTemp)));
    // No kept copy: refused, said, nothing changed.
    detail.clear();
    CHECK(!p.restore(keep + "/none", a.program, &detail) && !detail.empty() && read(a.program) == version_text("1.0.4"));
    // prune: every copy in the directory but the one named, a read-only one too.
    write(keep + "/1.0.1/agy", "old");
    fs::permissions(keep + "/1.0.1", fs::perms(0555));
    write(keep + "/1.0.2/agy" + std::string(kKeepTemp), "half");
    p.prune(keep, "1.0.4");
    std::vector<std::string> left = p.entries(keep);
    CHECK((left == std::vector<std::string>{"1.0.4"}));
    CHECK(read(kept) == version_text("1.0.4"));
    p.prune(base + "/no-such-dir", "x");   // nothing there: nothing done
}

// ---- update() and recover() over the real ports --------------------------------------------------------------------

struct Kind {
    const char* name;
    const char* harness;
    Shape (*make)(const std::string&, const std::string&);
    void (*install)(const std::string&, const std::string&, const std::string&, bool);
    const char* from;
    const char* to;
};

void test_steps(const Kind& k) {
    const Updater u = *Engine().updater(k.harness);
    // Kept: the new version stays, the copy of the one before is kept until the next step, older copies pruned.
    {
        const std::string base = root + "/" + k.name + "-kept";
        const std::string keep = base + "/keep";
        Fake f;
        f.program = k.make(base, k.from).program;
        f.latest = k.to;
        f.install = [&](const std::string& v) { k.install(base, k.from, v, false); };
        write(keep + "/0.0.1/old", "an older copy");
        Ports p = f.ports();
        const Result r = update(u, f.program, u.named() ? k.to : "", keep, {}, p);
        CHECK(r.end == Result::End::Kept && r.from == k.from && r.to == k.to && !r.back_failed);
        CHECK(f.installs == 1 && f.version() == k.to);
        CHECK((p.entries(keep) == std::vector<std::string>{k.from}));
    }
    // RolledBack: ai1 is not ready on the new version; the links are switched back (or the copy put back), the
    // version before answers, and the kept copy stays.
    {
        const std::string base = root + "/" + k.name + "-back";
        const std::string keep = base + "/keep";
        Fake f;
        f.program = k.make(base, k.from).program;
        f.latest = k.to;
        f.breaks = {k.to};
        f.install = [&](const std::string& v) { k.install(base, k.from, v, false); };
        Ports p = f.ports();
        const std::vector<Link> before = p.chain(f.program);
        const Kept kp = kept_paths(f.program, k.from, keep, p);
        CHECK(!kp.unit.empty() && !kp.program.empty());
        const Result r = update(u, f.program, u.named() ? k.to : "", keep, {}, p);
        CHECK(r.end == Result::End::RolledBack && r.to == k.to && !r.back_failed);
        CHECK(r.why.kind == "not-ready-after" && r.why.get("ai") == "ai1");
        CHECK(f.version() == k.from);
        CHECK(p.chain(f.program) == before);
        CHECK(there(kp.unit) && version_in(read(kp.program)) == k.from);
    }
    // A stop after the install (and the updater removed the version before): meanwhile starts run the kept copy; the
    // recovery puts it back where the last link names and switches the link, or puts it over the program; a second
    // recovery has nothing to do.
    {
        const std::string base = root + "/" + k.name + "-stop";
        const std::string keep = base + "/keep";
        Fake f;
        f.program = k.make(base, k.from).program;
        f.latest = k.to;
        f.install = [&](const std::string& v) { k.install(base, k.from, v, true); };
        Ports p = f.ports();
        const std::vector<Link> before = p.chain(f.program);
        const std::string unit_before = before.empty() ? f.program : p.real(before.back().path);
        const Kept kp = kept_paths(f.program, k.from, keep, p);
        // What update() does up to the stop: the copy kept where kept_paths says, the install run.
        std::string kept, detail;
        CHECK(p.keep(before.empty() ? f.program : unit_before, keep + "/" + k.from,
                     fs::path(kp.unit).filename().string(), &kept, &detail));
        CHECK(kept == kp.unit);
        f.install(k.to);
        CHECK(f.version() == k.to);
        if (!before.empty()) CHECK(!there(unit_before));   // the version before is gone
        Book b;
        b.from = k.from;
        b.interrupted = true;
        b.kept_unit = kp.unit;
        b.kept_program = kp.program;
        const std::string pin = pin_for(b, keep, p);
        CHECK(pin == kp.program && version_in(read(pin)) == k.from);
        Result r = recover(f.program, k.from, b.kept_unit, keep, p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed && r.to == k.to);
        CHECK(f.version() == k.from);
        CHECK(there(kp.unit));   // the kept copy stays until prune
        if (!before.empty()) CHECK(there(unit_before) && p.real(f.program) == p.real(pin).replace(0, kp.unit.size(), unit_before));
        r = recover(f.program, k.from, b.kept_unit, keep, p);
        CHECK(r.end == Result::End::Nothing);
        // A v1.0.80 book names no copy: the one whole copy in keep/<from> is it; a stop's temporary there is not.
        write(keep + "/" + k.from + "/zz" + std::string(kKeepTemp), "half a copy");
        f.install(k.to);
        r = recover(f.program, k.from, "", keep, p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed && f.version() == k.from);
    }
}

} // namespace

int main() {
    char tmpl[] = "vendor_update_posix.XXXXXX";
    if (::mkdtemp(tmpl) == nullptr) {
        std::perror("mkdtemp");
        return 2;
    }
    char* real = ::realpath(tmpl, nullptr);
    if (real == nullptr) {
        std::perror("realpath");
        return 2;
    }
    root = real;
    std::free(real);

    test_chain_real_exists();
    test_relink();
    test_keep();
    test_restore_prune();
    test_steps({"claude", "claude", claude_shape, install_claude, "2.1.289", "2.1.333"});
    test_steps({"codex", "codex", codex_shape, install_codex, "0.153.4", "0.154.0"});
    test_steps({"antigravity", "antigravity", plain_shape, install_plain, "1.0.4", "1.0.5"});

    if (!remove_tree(root)) {
        std::fprintf(stderr, "could not remove %s\n", root.c_str());
        ++failures;
    }
    if (failures != 0) {
        std::fprintf(stderr, "app_drivers_vendor_update_posix: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_drivers_vendor_update_posix: all checks passed\n");
    return 0;
}
