// Unit tests of the client UI bundle from the server (src/sync/ui_bundle.h, models/UiBundle.tla): the stamp, which is
// policy/native's; the server's decision per link (sticky once the stamps differ, nothing to a window that does not take
// it); the window's decision (in sync, refused before, kept over the person's own edit, checked); the state's diff,
// which carries the bundle only where its stamp changed and reads back the bytes as sent, refusing a stamp they do not
// make; and the Hello, which carries the window's stamp and reads through to an end that does not know it. Logic only:
// no clock, no file, no socket.

#include <cstdio>
#include <memory>
#include <string>

#include "sync/actions.h"
#include "sync/codec.h"
#include "sync/formats.h"
#include "sync/sessions.h"
#include "sync/ui_bundle.h"
#include "sync/wire.h"

namespace {

using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

void stamps() {
    // FNV-1a 64 of "a", and of the empty bundle (none): the stamp policy.verdict.json names (policy/native stamp).
    CHECK(uiBundleStamp("a") == "af63dc4c8601ec8c");
    CHECK(uiBundleStamp("") == "");
    CHECK(uiBundleStamp("{\"version\":1}") != uiBundleStamp("{\"version\":2}"));
    CHECK(makeUiBundle("{}")->stamp == uiBundleStamp("{}"));
}

void serverDecision() {
    // A window that does not take it (an older one) is carried nothing, whatever the stamps.
    UiBundleLink old;
    old.hello = "1111";
    CHECK(!old.carries("2222"));
    CHECK(!old.sent);

    // A window in step at connect is carried nothing, until a deploy changes the server's.
    UiBundleLink link;
    link.takes = true;
    link.hello = "1111";
    CHECK(!link.carries("1111"));
    CHECK(link.carries("2222"));
    // Sticky: a deploy back to the Hello's stamp is carried too (models/UiBundle.tla, the "unsticky" witness).
    CHECK(link.carries("1111"));
    // A server with no bundle carries none.
    UiBundleLink none;
    none.takes = true;
    CHECK(!none.carries(""));

    // A window with no bundle file of its own (stamp empty) is carried the server's.
    UiBundleLink bare;
    bare.takes = true;
    CHECK(bare.carries("2222"));
}

void windowDecision() {
    using Step = UiBundleWindow::Step;
    UiBundleWindow w;
    w.connected("L");
    // Its file is already the server's: in sync, and that is what it agrees on now.
    CHECK(w.got("L", "L") == Step::InSync);
    CHECK(w.base() == "L");
    // A new one, over the file it agreed on: check it.
    CHECK(w.got("S", "L") == Step::Check);
    w.checked("S", false);   // refused by the window's validator
    CHECK(w.refused() == "S");
    CHECK(w.base() == "L");
    CHECK(w.got("S", "L") == Step::Refused);   // the same bytes, the same verdict: not checked again
    CHECK(w.got("T", "L") == Step::Check);
    w.checked("T", true);
    CHECK(w.base() == "T");
    // The person applies their own on this machine: it stands over every bundle until the next connect.
    CHECK(w.got("U", "E") == Step::Kept);
    CHECK(w.base() == "T");
    w.connected("E");
    CHECK(w.got("U", "E") == Step::Check);
    // A window with no file of its own (empty stamp) takes the server's.
    UiBundleWindow bare;
    bare.connected("");
    CHECK(bare.got("S", "") == Step::Check);
    CHECK(std::string(stepName(Step::Kept)) == "kept");
}

Sessions withBundle(const std::string& bytes) {
    Sessions s;
    s.setUiBundle(makeUiBundle(bytes));
    return s;
}

void stateDiffs() {
    const std::string bytes = "{\"version\":1,\"side\":\"client\",\"sources\":{},\"config\":{\"caf\\u00e9\":1}}\xc3\xa9";
    const Sessions empty;
    const Sessions one = withBundle(bytes);
    CHECK(!(one == empty));
    CHECK(one == withBundle(bytes));           // equal by stamp, not by pointer

    // The first diff carries it whole, its bytes exactly as sent.
    Sessions window;
    window.apply_string(one.diff_from(empty));
    CHECK(window.uiBundle() != nullptr);
    CHECK(window.uiBundle()->bytes == bytes);
    CHECK(window.uiBundle()->stamp == uiBundleStamp(bytes));
    CHECK(window == one);

    // A diff where it did not change carries none, and the reader keeps the one it holds (the same object). (Equal
    // states make no diff at all: something else changes here.)
    const UiBundleRef held = window.uiBundle();
    CHECK(one.diff_from(window).empty());
    Sessions viewing = one;
    viewing.setViewing(7);
    const std::string unchanged = viewing.diff_from(window);
    const codec::SessionsChange read = [&] {
        int unknown = 0;
        return codec::readTables(unchanged, &unknown);
    }();
    CHECK(read.uiBundle == nullptr);
    window.apply_string(unchanged);
    CHECK(window.uiBundle() == held);
    CHECK(window.viewing() == 7);

    // A deploy: a new one is carried.
    const Sessions two = withBundle(bytes + " ");
    window.apply_string(two.diff_from(window));
    CHECK(window.uiBundle()->bytes == bytes + " ");

    // A diff from a server that sends none (an older one) leaves the window's state with none.
    Sessions plain;
    plain.apply_string(empty.diff_from(empty));
    CHECK(plain.uiBundle() == nullptr);

    // A stamp the bytes do not make is the sender's bug: refused as any malformed diff, the state unchanged.
    codec::SessionsChange forged;
    auto bad = std::make_shared<UiBundle>();
    bad->bytes = "{}";
    bad->stamp = "0000000000000000";
    forged.uiBundle = bad;
    bool threw = false;
    try {
        int unknown = 0;
        codec::readTables(codec::writeTables(forged), &unknown);
    } catch (const BadDiff&) {
        threw = true;
    }
    CHECK(threw);
}

void clientTemplates() {
    Hello window = kWindowHello;
    window.capabilities = std::string(kCapUiBundle) + " " + kCapClientTemplate;
    Hello back;
    std::string why;
    CHECK(readHello(helloText(window), &back, &why));
    CHECK(hasCapability(back.capabilities, kCapClientTemplate));
    CHECK(hasCapability(back.capabilities, kCapUiBundle));
    window.capabilities = kCapUiBundle;
    CHECK(readHello(helloText(window), &back, &why));
    CHECK(!hasCapability(back.capabilities, kCapClientTemplate));

    const Sessions plain = withBundle("{}");
    Sessions client;
    client.apply_string(plain.diff_from(Sessions{}));
    CHECK(!client.clientTemplate());

    // At the codec boundary the template is opaque bytes. Exercise a full-sized payload, including a zero byte.
    std::string bytes(kMaxClientTemplateBytes, 'a');
    bytes[10] = '\0';
    Sessions server = plain;
    server.setClientTemplate(std::make_shared<const std::string>(bytes));
    CHECK(!(plain == server));
    client.apply_string(server.diff_from(client));
    const auto kept = client.clientTemplate();
    CHECK(kept && *kept == bytes);
    CHECK(client == server);
    CHECK(server.diff_from(client).empty());

    // The sender may build a fresh object with identical bytes. Other changes still travel on their own.
    server.setClientTemplate(std::make_shared<const std::string>(bytes));
    server.setViewing(12);
    const auto diff = server.diff_from(client);
    int unknown = 0;
    CHECK(!codec::readTables(diff, &unknown).clientTemplate);
    CHECK(unknown == 0);
    client.apply_string(diff);
    CHECK(client.clientTemplate() == kept);
    CHECK(client == server);

    // Refuse an oversized field before applying any other part of the diff.
    codec::SessionsChange bad;
    bad.clientTemplate = std::make_shared<const std::string>(kMaxClientTemplateBytes + 1, 'x');
    const auto malformed = codec::writeTables(bad);
    bool threw = false;
    try {
        client.apply_string(malformed);
    } catch (const BadDiff&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(client == server);
}

// The request and receipt are per-link messages. A later diff withdraws a
// pending request while preserving the unrelated UI bundle.
void clientCalls() {
    const std::string request = R"({"verb":"check","config":{"version":1,"settings":{}}})";
    Sessions window = withBundle("{}");
    Sessions server = window;
    server.setClientCall(8, request);
    window.apply_string(server.diff_from(window));
    CHECK(window == server && window.clientCallId() == 8 && window.clientCall() == request);
    server.setViewing(12);
    window.apply_string(server.diff_from(window));
    CHECK(window.clientCallId() == 8 && window.clientCall() == request);
    server.setClientCall(0, {});
    window.apply_string(server.diff_from(window));
    CHECK(window == server && window.clientCallId() == 0 && window.clientCall().empty());
    CHECK(window.uiBundle() && window.uiBundle()->bytes == "{}");

    Action answer;
    answer.num = 17;
    answer.request = 8;
    answer.kind = ActionKind::ClientReply;
    answer.text = R"({"ok":true})";
    int unknown = 0;
    const auto got = codec::readActionsTables(codec::writeActionsTables(17, {answer}, 0), &unknown);
    CHECK(!unknown && got.size() == 1 && got.front() == answer);
}

void hellos() {
    Hello window = kWindowHello;
    window.capabilities = kCapUiBundle;
    window.uiBundle = "0123456789abcdef";
    Hello back;
    std::string why;
    CHECK(readHello(helloText(window), &back, &why));
    CHECK(back == window);
    CHECK(hasCapability(back.capabilities, kCapUiBundle));
    // A window from before it states neither, and reads as taking none.
    CHECK(readHello(helloText(kWindowHello), &back, &why));
    CHECK(back.uiBundle.empty());
    CHECK(!hasCapability(back.capabilities, kCapUiBundle));
    // The server's Hello never names it: a window takes the bundle only from a server's state, never asks for it.
    CHECK(!hasCapability(kHello.capabilities, kCapUiBundle));
}

} // namespace

int main() {
    stamps();
    serverDecision();
    windowDecision();
    stateDiffs();
    clientTemplates();
    clientCalls();
    hellos();
    if (failures != 0) {
        std::fprintf(stderr, "ui_bundle_test: %d failures\n", failures);
        return 1;
    }
    std::printf("ui_bundle_test: ok\n");
    return 0;
}
