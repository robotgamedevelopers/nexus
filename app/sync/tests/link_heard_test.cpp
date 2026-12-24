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

bool lost(const LinkHeard& h, std::uint64_t now) { return link_lost(LinkPhase::Connected, h.heard_ms_ago(now)); }

void the_decision() {
    LinkHeard h;
    check(!h.observe(false, 0, 1000) && h.heard_ms_ago(900000) == 0, "a link with no state is not judged by its silence");
    check(!h.observe(true, 5, 1000), "nothing is asked of a link just made");
    check(!h.observe(true, 5, 3999) && !h.asked(), "nor before three seconds");
    check(h.observe(true, 5, 4000) && h.asked(), "asked at three seconds");
    check(!h.observe(true, 5, 5000), "and once");
    check(h.heard_ms_ago(6999) == 5999 && !lost(h, 6999), "not yet lost");
    check(h.heard_ms_ago(7000) == kQuietMs && lost(h, 7000), "lost at six seconds, as in v1");
    check(!h.observe(true, 6, 90000) && !h.asked() && !lost(h, 90000), "any arrival ends it at once");
    check(h.observe(true, 6, 4000000) && !lost(h, 4000000), "after an hour with no frame it asks before it judges");
    check(!h.observe(false, 6, 4000500) && !h.asked() && h.heard_ms_ago(5000000) == 0, "a new link starts again");
    check(!h.observe(true, 6, 4100000) && !lost(h, 4100000), "and its first state counts as heard");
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
    check(!own.read(std::nullopt, true, 1, 1000).ask && own.read(std::nullopt, true, 1, 4000).ask, "the window asks");
    check(!own.read(std::nullopt, true, 1, 6999).lost() && own.read(std::nullopt, true, 1, 7000).lost(), "lost at six seconds");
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

}  // namespace

int main() {
    the_decision();
    a_transport_that_knows();
    the_question();
    std::puts("link_heard_test: ok");
    return 0;
}
