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

void the_question() {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    check(st::Store::open(fs, "heard", st::OpenOptions{}, store).is_ok(), "store");
    MemoryChannelPair link;
    ServerSync server(*store, link.server_side());
    WindowSync window(link.window_side());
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
    link.set_outage(true);
    window.ask_heard();
    link.set_outage(false);
    turns(1);
    check(window.arrivals() > answered, "a question the link refused is asked again");
}

}  // namespace

int main() {
    the_decision();
    the_question();
    std::puts("link_heard_test: ok");
    return 0;
}
