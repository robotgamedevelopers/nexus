// The hand-over of a hook's mail (app/engine/outside_bus_port.h): real files in a directory of the test's own, the
// helper's steps done by the test. No program, no time. What it holds:
//   a text over what the bus takes, or that is not text, is never given in memory: it goes to a file, and is put, whole
//   and private, where its recipient can read it, never through a link;
//   a keep that fails says why; one that is done is v1's envelope, whole, for a long text too;
//   once the hook is asked to end nothing new is read, and a long copy is given up;
//   the helper's script drops the bus's password before it runs anything.
#include "app/engine/outside_bus_port.h"
#include "core/platform/platform.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app;
using namespace nexus::app::engine;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(expr)) {                                                   \
            ++g_failed;                                                  \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        }                                                                \
    } while (0)

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

struct Rig {
    explicit Rig(const char* name) : dir(fs::current_path() / name) {
        (void)nexus::core::platform::remove_tree(dir.string());
        for (const char* d : {"run", "state", "work"}) fs::create_directories(dir / d);
        cfg.state_dir = (dir / "state").string();
        cfg.inbox = "ada";
        cfg.address = "127.0.0.1:6400";
        cfg.text_limit = 1000;
        port = std::make_unique<HookPort>(cfg, [this](OutsideEvent ev) { events.push_back(std::move(ev)); });
    }
    ~Rig() {
        for (int fd : pipes) (void)::close(fd);
        (void)nexus::core::platform::remove_tree(dir.string());
    }
    // The helper puts a message in place and reads its pipe.
    int helper(const std::string& id, const std::string& body) {
        const fs::path part = dir / "run" / ("part." + id), in = dir / "run" / ("in." + id);
        fs::create_directory(part);
        std::ofstream(part / "m", std::ios::binary) << id << "\tmill\t-\ta subject\t" << body << "\n";
        CHECK(::mkfifo((part / "a").c_str(), 0600) == 0);
        fs::rename(part, in);
        pipes.push_back(::open((in / "a").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        return pipes.back();
    }
    OutsideEvent pass() {
        CHECK(port->pass((dir / "run").string()) == ServerAsk::Nothing);
        CHECK(events.size() == 1);
        OutsideEvent ev = events.empty() ? OutsideEvent{} : events.front();
        events.clear();
        return ev;
    }
    fs::path dir;
    HookPort::Config cfg;
    std::vector<OutsideEvent> events;
    std::vector<int> pipes;
    std::unique_ptr<HookPort> port;
};

std::string word(int pipe) {
    char w[8];
    const ssize_t n = ::read(pipe, w, sizeof w);
    return n > 0 ? std::string(w, static_cast<std::size_t>(n)) : std::string();
}

void long_text_goes_to_a_file() {
    Rig r("port_long");
    const std::string text(300000, 'x');
    const int pipe = r.helper("1-0", text);
    OutsideEvent ev = r.pass();
    CHECK(ev.kind == OutsideEvent::Kind::Delivery && ev.in_file && ev.bytes == text.size());
    CHECK(ev.delivery && ev.delivery->body.empty() && ev.delivery->from == "mill");
    r.port->place(ev.number, (r.dir / "work").string());
    ev = r.pass();
    CHECK(ev.kind == OutsideEvent::Kind::StepDone && ev.ok);
    CHECK(ev.text.rfind("incoming/bus-", 0) == 0);
    CHECK(read_file(r.dir / "work" / ev.text) == text);
    struct stat st{};
    CHECK(::stat((r.dir / "work" / ev.text).c_str(), &st) == 0 && (st.st_mode & 077) == 0);
    CHECK(word(pipe).empty());  // nothing is said before the loop says it
    r.port->answer(ev.number, true);
    (void)r.port->pass((r.dir / "run").string());
    CHECK(word(pipe) == "K\n");
    r.port->answer(ev.number, false);
    (void)r.port->pass((r.dir / "run").string());
    CHECK(word(pipe).empty());  // answered once

    // What is not text goes the same way, however short, and as it was sent.
    (void)r.helper("2-0", "\xff\xfe not text");
    ev = r.pass();
    CHECK(ev.in_file && ev.delivery->body.empty() && ev.bytes == 11);
    r.port->place(ev.number, (r.dir / "work").string());
    ev = r.pass();
    CHECK(ev.ok && read_file(r.dir / "work" / ev.text) == "\xff\xfe not text");
    // Exactly the limit is given in memory.
    (void)r.helper("3-0", std::string(1000, 'y'));
    ev = r.pass();
    CHECK(!ev.in_file && ev.delivery->body.size() == 1000);
}

void places_through_no_link() {
    Rig r("port_link");
    fs::create_directory(r.dir / "elsewhere");
    fs::create_directory_symlink(r.dir / "elsewhere", r.dir / "work" / "incoming");
    (void)r.helper("1-0", std::string(5000, 'x'));
    OutsideEvent ev = r.pass();
    r.port->place(ev.number, (r.dir / "work").string());
    ev = r.pass();
    CHECK(!ev.ok && !ev.text.empty());
    CHECK(fs::is_empty(r.dir / "elsewhere"));
    r.port->place(ev.number, "");
    ev = r.pass();
    CHECK(!ev.ok);
}

void keeps_the_whole_envelope() {
    Rig r("port_keep");
    const std::string text(5000, 'z');
    (void)r.helper("1-0", text);
    OutsideEvent ev = r.pass();
    // Its place is taken by a file: said, and no envelope.
    std::ofstream(r.dir / "state" / "bus-filtered") << "x";
    r.port->keep(ev.number, false);
    ev = r.pass();
    CHECK(ev.kind == OutsideEvent::Kind::StepDone && !ev.ok && !ev.text.empty());
    fs::remove(r.dir / "state" / "bus-filtered");
    for (const bool refused : {false, true}) {
        r.port->keep(ev.number, refused);
        ev = r.pass();
        CHECK(ev.ok);
        const fs::path at = kept_envelope_path(r.cfg.state_dir, refused, r.cfg.address, "ada", "1-0");
        const std::string bytes = read_file(at);
        CHECK(bytes.rfind(std::string("NBUS\x01", 5), 0) == 0);
        CHECK(bytes.size() == 5 + 7 * 4 + r.cfg.address.size() + 3 + 3 + 4 + 0 + 9 + text.size());
        CHECK(bytes.substr(bytes.size() - text.size()) == text);
        struct stat st{};
        CHECK(::stat(at.c_str(), &st) == 0 && (st.st_mode & 077) == 0);
    }
    // The stranger's file marks it as filtered before; the other does not.
    (void)r.helper("1-0-b", "x");
    ev = r.pass();
    CHECK(ev.kind == OutsideEvent::Kind::BadDelivery);  // an id that is not one
}

void asked_to_end_it_stops() {
    Rig r("port_end");
    (void)r.helper("1-0", std::string(5000, 'x'));
    const OutsideEvent ev = r.pass();
    r.port->ask(ServerAsk::End);
    r.port->place(ev.number, (r.dir / "work").string());
    (void)r.helper("2-0", "later");
    CHECK(r.port->pass((r.dir / "run").string()) == ServerAsk::End);
    CHECK(r.events.size() == 1 && r.events[0].kind == OutsideEvent::Kind::StepDone && !r.events[0].ok);
    r.port->ask(ServerAsk::Kill);
    r.port->ask(ServerAsk::End);
    CHECK(r.port->pass((r.dir / "run").string()) == ServerAsk::Kill);  // a kill is not taken back
}

void the_script_drops_the_password() {
    const auto words = outside_deliver_words();
    CHECK(words.size() == 4 && words[0] == "/bin/sh" && words[2].rfind("unset NOVA_BUS_PASSWORD;", 0) == 0);
}

// v1's length for a prompt: 4,096 bytes of text go in it, one more is a file (no text_limit set, as the engine).
void a_prompt_takes_four_kib() {
    CHECK(HookPort::Config{}.text_limit == 4096);
    for (const std::size_t length : {std::size_t{4096}, std::size_t{4097}}) {
        Rig r("port_inline");
        r.cfg.text_limit = HookPort::Config{}.text_limit;
        r.port = std::make_unique<HookPort>(r.cfg, [&r](OutsideEvent ev) { r.events.push_back(std::move(ev)); });
        (void)r.helper("1-0", std::string(length, 'x'));
        CHECK(r.pass().in_file == (length > 4096));
    }
}

}  // namespace

int main() {
    a_prompt_takes_four_kib();
    long_text_goes_to_a_file();
    places_through_no_link();
    keeps_the_whole_envelope();
    asked_to_end_it_stops();
    the_script_drops_the_password();
    std::printf("app_engine_outside_port_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
