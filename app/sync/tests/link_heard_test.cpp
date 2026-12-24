// When a silent server counts as lost (link_heard.h), with the clock an argument: the decision alone, then the question
// the window asks over the real WindowSync and ServerSync.
#include "link_heard.h"
#include "session_cursor.h"
#include "store.h"
#include "sync.h"

#include <cstdio>
#include <cstdlib>
#include <memory>

using namespace nexus::app::sync;
namespace st = nexus::app::store;

namespace {

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "link_heard_test: FAILED: %s\n", what);
    std::exit(1);
}

void the_decision() {
    LinkHeard h;
    std::uint64_t now = 1000, arrivals = 5;
    bool ready = false;
    const auto frame = [&](std::uint64_t after) {
        now += after;
        return h.read(std::nullopt, ready, arrivals, now);
    };
    for (int i = 0; i < 20; ++i) check(!frame(1000).ask && h.heard_ms_ago() == 0, "a link with no state is not judged by its silence");
    ready = true;
    check(!frame(1000).ask, "nothing is asked of a link just made");
    check(!frame(1000).ask && !frame(1000).ask && !frame(999).ask, "nor before three seconds");
    check(frame(1).ask && h.asked(), "asked at three seconds");
    check(!frame(1000).ask && !frame(1000).ask, "and once");
    check(!frame(999).lost() && h.heard_ms_ago() == 5999, "not yet lost");
    check(frame(1).lost() && h.heard_ms_ago() == kQuietMs, "lost at six seconds, as in v1");
    ++arrivals;
    check(!frame(1000).lost() && !h.asked(), "any arrival ends it at once");

    // The window's own pause, with nothing asked, and with a question on its way whose answer waited as well.
    check(!frame(3600000).lost(), "an hour with no frame is not the server's silence");
    while (!frame(1000).ask) {
    }
    check(!frame(3600000).lost(), "nor with a question open");
    ++arrivals;
    check(!frame(16).lost() && h.heard_ms_ago() == 0, "and its answer is read next");
    // A dead server is found all the same by a window that draws seldom.
    int frames = 1;
    while (!frame(60000).lost()) ++frames;
    check(frames == 6, "six frames, however far apart");

    ready = false;
    check(!frame(1000).ask && !h.asked() && h.heard_ms_ago() == 0, "a new link starts again");
}

// Of a server on another machine its transport says how the link stands, and that is all that counts.
void a_transport_that_knows() {
    LinkHeard h;
    ChannelTransport::Standing s;
    check(h.read(s, false, 0, 1000).phase == LinkPhase::Connecting, "on its way");
    s.problem = "no route";
    check(h.read(s, false, 0, 1000).phase == LinkPhase::Failed, "an attempt that failed");
    s = {true, 200, "", "studio"};
    check(!h.read(s, true, 7, 2000).lost(), "heard");
    const auto silent = h.read(s, true, 7, 9000000);
    check(!silent.ask && !silent.lost() && silent.heard_ms_ago == 200, "never asked: its own link beats");
    check(h.read({{true, kQuietMs, "", "studio"}}, true, 7, 9000001).lost(), "quiet by its own count");
    s.connected = false;    // the server ended the session, or was not heard: the state it had is still held
    check(h.read(s, true, 7, 9000002).lost(), "lost at once");
    // Core's own child: its transport says nothing, so the window asks.
    LinkHeard own;
    bool asked = false;
    for (std::uint64_t now = 1000; now <= 7000; now += 1000) asked = own.read(std::nullopt, true, 1, now).ask || asked;
    check(asked && link_lost(LinkPhase::Connected, own.heard_ms_ago()), "the window asks, and finds it lost");
    check(own.read(std::nullopt, false, 1, 7001).phase == LinkPhase::Connecting, "a link with no state");
}

struct Refusing final : ChannelTransport {
    explicit Refusing(ChannelTransport& over) : to(over) {}
    ChannelTransport& to;
    bool refuses = false;
    Status send(const std::string& channel, const void* data, std::size_t size) override {
        return refuses ? Status::make(Code::Busy, "full") : to.send(channel, data, size);
    }
    Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
        return to.receive(channel, data, capacity, got);
    }
};

void the_question() {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    check(st::Store::open(fs, "heard", st::OpenOptions{}, store).is_ok(), "store");
    MemoryChannelPair link;
    ServerSync server(*store, link.server_side());
    Refusing transport(link.window_side());
    WindowSync window(transport);
    check(server.start().is_ok(), "server");
    const auto turns = [&](int n) {
        for (int i = 0; i < n; ++i) check(window.tick().is_ok() && server.tick().is_ok(), "a turn");
        check(window.tick().is_ok(), "the window reads");
    };
    turns(3);
    check(window.ready(), "the window has its server's state");
    const auto still = window.arrivals();
    turns(5);
    check(window.arrivals() == still, "a server with nothing new says nothing");
    window.ask_heard();
    check(window.arrivals() == still, "asking is not hearing");
    turns(1);
    const auto answered = window.arrivals();
    check(answered > still, "a server that runs answers");
    turns(3);
    check(window.arrivals() == answered, "once");
    check(window.last_error().is_ok(), "and the answer is no error");

    // The link takes nothing: the question is kept, and goes when it does.
    transport.refuses = true;
    window.ask_heard();
    transport.refuses = false;
    turns(1);
    check(window.arrivals() > answered, "a question the link refused is asked again");
}

// A server that knows this window as one of wire 2.0 refuses with a SyncError: an answer, and no fault of the link.
void an_older_wire_answers_too() {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    check(st::Store::open(fs, "older", st::OpenOptions{}, store).is_ok(), "store");
    MemoryChannelPair link;
    ServerSync server(*store, link.server_side());
    WindowOptions old;
    old.version.wire_minor = 0;
    WindowSync window(link.window_side(), old);
    check(server.start().is_ok(), "server");
    for (int i = 0; i < 4; ++i) check(window.tick().is_ok() && server.tick().is_ok(), "a turn");
    check(window.tick().is_ok() && window.ready(), "its state");
    const auto before = window.arrivals();
    window.ask_heard();
    check(server.tick().is_ok() && window.tick().is_ok() && window.arrivals() > before, "answered, and the link goes on");
    check(window.last_error().is_ok(), "with no error kept");
    check(window.request_blob("no-such-image").is_ok() && server.tick().is_ok() && !window.tick().is_ok(),
          "any other blob's refusal is still the error it was");
}

}  // namespace

int main() {
    the_decision();
    a_transport_that_knows();
    the_question();
    an_older_wire_answers_too();
    std::puts("link_heard_test: ok");
    return 0;
}
