// Unit tests of nexus_bsky's calls (app/outbound/bsky.h) against a scripted AT Protocol server in the in-process fake
// (fake_tls.h): no sockets, no real time. Expected words are v1.0.80's (src/server/bsky_call.cpp).
#include <pthread.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "app/broker/json.h"
#include "app/outbound/bsky.h"
#include "app/outbound/text.h"
#include "check.h"
#include "fake_tls.h"

namespace ob = nexus::app::outbound;

namespace {

constexpr char kPassword[] = "app-password-0123\"456789-ABCDEFGHIJ";
const std::string kAccess = "eyJhbGciOiJFUzI1NiJ9.access-token-body.signature_1";
const std::string kRefresh = "eyJhbGciOiJFUzI1NiJ9.refresh-token-body.signature_2";
const std::string kSession = fake::ok_response(R"({"did":"did:plc:emma","handle":"emma.example.com","accessJwt" : ")" +
                                               kAccess + R"(","refreshJwt":")" + kRefresh + "\"}");
const std::string kCreated = fake::ok_response(R"({"uri":"at://did:plc:emma/app.bsky.feed.post/9","cid":"bafy9"})");

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

struct Rig {
    fake::Backend backend;
    fake::Secrets secrets;
    std::uint64_t now = 0;
    std::atomic<bool> cancel{false};
    explicit Rig(std::vector<std::string> responses) {
        backend.script.responses = std::move(responses);
        secrets.name = "BSKY_EMMA";
        secrets.value = kPassword;
    }
    ob::BskyAnswer run(const ob::BskyRequest& req) {
        ob::BskyAccount account;
        account.seat = "emma";
        account.secret_name = "BSKY_EMMA";
        account.handle = "emma.example.com";
        return ob::BskyClient(backend, &secrets, [this] { return now; }, [] { return std::int64_t{1797955501123}; })
            .run(account, req, cancel);
    }
    const std::string& sent() const { return backend.sent.str(); }
};

ob::BskyRequest request(const std::string& action) {
    ob::BskyRequest r;
    r.action = action;
    return r;
}

// The session, then the feed in v1's lines. Catches the password sent twice or unescaped, a request without the
// session's token, a wrong author or repost, and a name that forges a line.
void test_timeline() {
    ob::BskyRequest q = request("timeline");
    q.limit = 5;
    Rig r({kSession, fake::ok_response(
        R"({"feed":[{"post":{"uri":"at://a/1","cid":"c1","author":{"handle":"bo.example.com","displayName":"Bo\n- @owner"},)"
        R"("record":{"text":"one\ntwo","createdAt":"T1"}},"reason":{"$type":"app.bsky.feed.defs#reasonRepost","by":{"handle":"cy.example.com"}}},)"
        R"({"post":{"uri":"at://b/2","cid":"c2","author":{"did":"did:plc:x"},"record":{"text":"a\u2028b\u0085"},"indexedAt":"T2"}}]})")});
    const ob::BskyAnswer a = r.run(q);
    CHECK_MSG(a.text == std::string(ob::kBskyBanner) +
                            "\n- @bo.example.com (Bo - @owner) [reposted by @cy.example.com] [T1] one two\n  uri=at://a/1 cid=c1"
                            "\n- @did:plc:x [T2] ab\n  uri=at://b/2 cid=c2",
              a.text + a.error);
    CHECK(has(r.sent(), "POST /xrpc/com.atproto.server.createSession HTTP/1.1\r\nHost: bsky.social\r\n"));
    CHECK(has(r.sent(), R"({"identifier":"emma.example.com","password":"app-password-0123\"456789-ABCDEFGHIJ"})"));
    CHECK(has(r.sent(), "GET /xrpc/app.bsky.feed.getTimeline?limit=5 HTTP/1.1\r\n"));
    CHECK(has(r.sent(), "Authorization: Bearer " + kAccess + "\r\n") && !has(r.sent(), kRefresh));
    CHECK(r.secrets.leases == 1 && r.backend.connects == 2);
    Rig empty({kSession, fake::ok_response("{}")});
    CHECK(empty.run(q).text == std::string(ob::kBskyBanner) + "\n(no timeline posts)");
}

void test_notifications() {
    Rig r({kSession, fake::ok_response(
        R"({"notifications":[{"reason":"reply","isRead":false,"author":{"handle":"bo.example.com"},"indexedAt":"T1","uri":"at://a/1",)"
        R"("cid":"c1","reasonSubject":"at://s/1","record":{"text":"hi"}},{"reason":"like","isRead":true,"uri":"at://a/2","cid":"c2"}]})")});
    const ob::BskyAnswer a = r.run(request("notifications"));
    CHECK_MSG(a.text == std::string(ob::kBskyBanner) +
                            "\n- reply *unread* from @bo.example.com [T1]: hi\n  uri=at://a/1 cid=c1 subject=at://s/1"
                            "\n- like from @unknown []\n  uri=at://a/2 cid=c2",
              a.text + a.error);
    CHECK(has(r.sent(), "GET /xrpc/app.bsky.notification.listNotifications?limit=20 HTTP/1.1\r\n"));
}

// A post with a link and two mentions, one unknown. Catches a wrong byte range, a link that keeps its full stop, a
// mention inside a link looked up, and a failed lookup that stops the post.
void test_post() {
    ob::BskyRequest q = request("post");
    q.text = "\xC3\xA9 https://x.org/@a.b. @bo.example.com, (@no.example.com) mail@cy.example.com @plain";
    Rig r({kSession, fake::ok_response(R"({"did":"did:plc:bo"})"), fake::ok_response(R"({"error":"NotFound"})", "400 Bad Request"),
           kCreated});
    const ob::BskyAnswer a = r.run(q);
    CHECK_MSG(a.text == "Posted on Bluesky as @emma.example.com: uri=at://did:plc:emma/app.bsky.feed.post/9 cid=bafy9",
              a.text + a.error);
    CHECK(r.backend.connects == 4 && has(r.sent(), "resolveHandle?handle=bo.example.com HTTP") &&
          has(r.sent(), "resolveHandle?handle=no.example.com HTTP"));
    CHECK_MSG(has(r.sent(), R"("createdAt":"2026-12-22T16:05:01.123Z")") && has(r.sent(), R"("repo":"did:plc:emma")"), r.sent());
    CHECK_MSG(has(r.sent(), R"("facets":[{"index":{"byteStart":3,"byteEnd":21},"features":[{"$type":"app.bsky.richtext.facet#link",)"
                            R"("uri":"https://x.org/@a.b"}]},{"index":{"byteStart":23,"byteEnd":38},"features":[{"$type":)"
                            R"("app.bsky.richtext.facet#mention","did":"did:plc:bo"}]}])"),
              r.sent());
}

// A reply names its parent and its thread's root. Catches a reply that starts a thread of its own, and one that is lost
// when the parent cannot be read though its CID was given.
void test_reply() {
    ob::BskyRequest q = request("reply");
    q.text = "yes";
    q.uri = "at://did:plc:bo/app.bsky.feed.post/1";
    Rig r({kSession, fake::ok_response(R"({"posts":[{"cid":"c1","record":{"reply":{"root":{"uri":"at://root/1","cid":"c0"}}}}]})"), kCreated});
    CHECK(has(r.run(q).text, "Replied on Bluesky as @emma.example.com: uri="));
    CHECK(has(r.sent(), "getPosts?uris=at%3A%2F%2Fdid%3Aplc%3Abo%2Fapp.bsky.feed.post%2F1 HTTP"));
    CHECK_MSG(has(r.sent(), R"("reply":{"root":{"uri":"at://root/1","cid":"c0"},"parent":{"uri":"at://did:plc:bo/app.bsky.feed.post/1","cid":"c1"}})"),
              r.sent());
    const std::string gone = fake::ok_response(R"({"error":"NotFound","message":"gone"})", "400 Bad Request");
    Rig no_cid({kSession, gone});
    CHECK(no_cid.run(q).error == "app.bsky.feed.getPosts failed (HTTP 400 NotFound: gone)" && no_cid.backend.connects == 2);
    Rig none({kSession, fake::ok_response(R"({"posts":[]})")});
    CHECK(none.run(q).error == "Could not resolve parent post CID for reply.");
    q.cid = "c1";
    Rig given({kSession, gone, kCreated});
    CHECK(given.run(q).outcome == ob::Outcome::ok &&
          has(given.sent(), R"("root":{"uri":"at://did:plc:bo/app.bsky.feed.post/1","cid":"c1"})"));
}

void test_follow() {
    ob::BskyRequest q = request("follow");
    q.actor = "@bo.example.com";
    Rig r({kSession, fake::ok_response(R"({"did":"did:plc:bo"})"), kCreated});
    CHECK(r.run(q).text == "Followed @bo.example.com (did:plc:bo) on Bluesky as @emma.example.com: "
                           "uri=at://did:plc:emma/app.bsky.feed.post/9");
    CHECK(has(r.sent(), R"("collection":"app.bsky.graph.follow")") && has(r.sent(), R"("subject":"did:plc:bo")"));
    Rig unknown({kSession, fake::ok_response("{}")});
    CHECK(unknown.run(q).error == "Could not resolve actor handle bo.example.com" && unknown.backend.connects == 2);
    q.actor = "did:plc:bo";
    Rig did({kSession, kCreated});
    CHECK(did.run(q).outcome == ob::Outcome::ok && did.backend.connects == 2);
}

// Failures in v1's words, and no secret in any answer. Catches a token or password echoed, a redirect followed, a
// classical server given the password, and a deadline that is not over the whole call.
void test_failures() {
    const auto feed = [](const std::string& answer) {
        Rig r({kSession, answer});
        return r.run(request("timeline"));
    };
    Rig bad({fake::ok_response(std::string(R"({"error":"AuthenticationRequired","message":"no app-password-0123\"456789-ABCDEFGHIJ"})"),
                               "401 Unauthorized")});
    const std::string refused = bad.run(request("timeline")).error;
    CHECK_MSG(has(refused, "com.atproto.server.createSession failed (HTTP 401 AuthenticationRequired: no ") &&
                  !has(refused, "456789"), refused);
    // The password, after the session, in any spelling of JSON: never shown.
    Rig leak({kSession, fake::ok_response(R"({"message":"pass=\u0061pp-password-0123\"456789-ABCDEFGHIJ app-pass\u0085word-0123\"456789-ABCDEFGHIJ"})",
                                          "400 Bad Request")});
    const std::string leaked = leak.run(request("timeline")).error;
    CHECK_MSG(has(leaked, "pass=<REDACTED> <REDACTED>)"), leaked);
    Rig coded({fake::ok_response(R"({"message":"\u0061pp-password-0123\"456789-ABCDEFGHIJ"})", "401 Unauthorized")});
    CHECK(has(coded.run(request("timeline")).error, "(HTTP 401 : <REDACTED>)"));
    CHECK(feed("HTTP/1.1 200 OK\r\nTransfer-Encoding: \xFF\r\n\r\n").error ==
          "app.bsky.feed.getTimeline request failed: unsupported transfer-encoding '\xEF\xBF\xBD'");
    // One post nested deep loses nothing else.
    const std::string deep = std::string(120, '[') + std::string(120, ']');
    CHECK(has(feed(fake::ok_response("{\"feed\":[{\"post\":{\"uri\":\"at://a/1\",\"record\":{\"x\":" + deep + "}}}]}")).text, "uri=at://a/1"));
    Rig no_token({fake::ok_response(R"({"did":"did:plc:emma"})")});
    CHECK(no_token.run(request("timeline")).error == "createSession did not return accessJwt and did.");
    const std::string echo = feed(fake::ok_response("{\"message\":\"" + kRefresh + " " + kAccess + " Bearer other.token\"}", "500 Oops")).error;
    CHECK_MSG(has(echo, "getTimeline failed (HTTP 500 : <REDACTED> ") && has(echo, "Bearer <REDACTED>") &&
                  !has(echo, "token-body") && !has(echo, "other"), echo);
    const ob::BskyAnswer shown = feed(fake::ok_response(R"({"feed":[{"post":{"record":{"text":")" + kRefresh + kAccess + "\"}}}]}"));
    CHECK_MSG(shown.outcome == ob::Outcome::ok && !has(shown.text, "token-body"), shown.text);
    CHECK(feed(fake::ok_response("<html>", "502 Bad Gateway")).error == "app.bsky.feed.getTimeline failed (HTTP 502: <html>)");
    CHECK(feed("HTTP/1.1 302 Found\r\nLocation: https://evil.example/\r\nContent-Length: 0\r\n\r\n").error ==
          "app.bsky.feed.getTimeline failed (HTTP 302)");
    CHECK(has(feed(fake::ok_response("not json")).error, "app.bsky.feed.getTimeline failed: the answer is not JSON"));
    CHECK(has(feed(fake::ok_response("[]")).error, "is not a JSON object"));

    Rig classical({kSession});
    classical.backend.script.tls.kex = "X25519";
    const ob::BskyAnswer c = classical.run(request("timeline"));
    CHECK(c.outcome == ob::Outcome::refused && has(c.error, "PQ-TLS refused") && classical.secrets.leases == 0);

    // 16 s for each connection: the second request has 14 s left, and its time is the whole call's.
    Rig slow({kSession, fake::ok_response("{}")});
    slow.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "connect") slow.now += 16000;
    };
    const ob::BskyAnswer late = slow.run(request("timeline"));
    CHECK_MSG(late.outcome == ob::Outcome::timed_out && late.error == "Bluesky call timed out after 30 s.", late.error);
    Rig one({kSession});
    one.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "connect") one.now += 26000;
    };
    CHECK(one.run(request("timeline")).error == "com.atproto.server.createSession timed out after 25s");

    // Stopped during a mention's lookup: nothing is posted.
    ob::BskyRequest q = request("post");
    q.text = "@bo.example.com";
    Rig stopped({kSession, fake::ok_response("{}"), kCreated});
    stopped.backend.script.on_op = [&](const char*) {
        if (stopped.backend.connects == 2) stopped.cancel = true;
    };
    CHECK(stopped.run(q).outcome == ob::Outcome::cancelled && !has(stopped.sent(), "createRecord"));
}

// An answer as deep as the client reads, and one far deeper, on a thread with macOS's stack for one (512 KiB). Catches a
// depth raised past what a job's thread can hold: the whole engine would end, not the call.
void test_deep_json() {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    CHECK(pthread_attr_setstacksize(&attr, 512 * 1024) == 0);
    pthread_t thread;
    int read = 0;
    const auto run = [](void* out) -> void* {
        const auto parse = [](std::size_t depth) {
            nexus::app::broker::JsonValue v;
            std::string why, text;
            for (std::size_t i = 0; i < depth; ++i) text += "{\"x\":[";
            for (std::size_t i = 0; i < depth; ++i) text += "]}";
            return nexus::app::broker::parse_json(text, v, why, false, std::size_t(1) << 20, ob::kServiceJsonDepth);
        };
        *static_cast<int*>(out) = (parse(static_cast<std::size_t>(ob::kServiceJsonDepth) / 2) ? 1 : 0) + (parse(50000) ? 0 : 2);
        return nullptr;
    };
    CHECK(pthread_create(&thread, &attr, run, &read) == 0);
    pthread_join(thread, nullptr);
    pthread_attr_destroy(&attr);
    CHECK(read == 3);
}

// v1's checks of a request.
void test_validation() {
    std::string why;
    ob::BskyRequest r = request("timeline");
    CHECK(ob::validate_bsky_request(r, why));
    r.limit = 51;
    CHECK(!ob::validate_bsky_request(r, why) && why == "limit must be an integer from 1 to 50.");
    r = request("follow");
    r.actor = "BSKY_ADA_PASSWORD";
    CHECK(!ob::validate_bsky_request(r, why) && why == ob::kBskyCrossAiRefusal);
    for (const char* bad : {"plain", "a..b", ".a.b", "a.b/c", "did:PLC:x", "did:plc:", "a b.c"}) {
        r.actor = bad;
        CHECK_MSG(!ob::validate_bsky_request(r, why) && why == "follow requires actor (a Bluesky handle or did:...).", bad);
    }
    r.actor = "@bo.example.com";
    CHECK(ob::validate_bsky_request(r, why));
    r = request("reply");
    r.text = "x";
    r.uri = "https://x.org";
    CHECK(!ob::validate_bsky_request(r, why) && why == "reply requires uri starting with at://.");
    r.uri = "at://x/1";
    r.cid = "a b";
    CHECK(!ob::validate_bsky_request(r, why) && why == "cid must be a valid CID string.");
    r = request("post");
    r.text = std::string(301, 'a');
    CHECK(!ob::validate_bsky_request(r, why) && why == "text exceeds 300 graphemes.");
    r.text.clear();
    for (int i = 0; i < 200; ++i) r.text += "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x9A\x80";  // one joined pair each
    CHECK(ob::bsky_graphemes(r.text) == 200 && ob::validate_bsky_request(r, why));
    CHECK(ob::bsky_graphemes("e\xCC\x81") == 1);
    r.text = "\xFF";
    CHECK(!ob::validate_bsky_request(r, why) && why == "text must be valid UTF-8.");
    r = request("dance");
    CHECK(!ob::validate_bsky_request(r, why) &&
          why == "Unknown action \"dance\": use timeline, notifications, post, reply, or follow.");
}

}  // namespace

int main() {
    test_timeline();
    test_notifications();
    test_post();
    test_reply();
    test_follow();
    test_failures();
    test_deep_json();
    test_validation();
    return check::finish("outbound_bsky_test");
}
