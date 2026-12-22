// Trace walk binding app/outbound/models/OutboundCall.tla to the real HttpsClient (app/outbound/https_client.cpp).
//
// A seeded run of calls over the in-process fake backend (fake_tls.h): each call draws its handshake (hybrid,
// classical, unverified), its credential (none, a header, a lease that fails), its answer (length, chunked, until
// close; 0 to 5 body bytes against a bound of 3), reads of 1 to 3 bytes, partial writes, and, at the start of backend
// operations, clock ticks toward a deadline of 4 and cancel requests. After every step the client reports (its
// observer) the walk writes one record: the step and the client's own state, for OutboundCallTrace.tla to check.
// No real time, no threads, no sockets.
//
//   outbound_walk SEED STEPS OUT.tla [--faulty-keep-secret]
// --faulty-keep-secret records the credential as still held when a call ends: TLC must report Matches violated.
//
// Built with OUTBOUND_WALK_MAIL (app_outbound_mail_walk), each call is instead a nexus_mail list: an IMAP session that
// reads the greeting before it sends, then sends after reading, over the same Connection; its bound is 400 bytes
// (OutboundCallMailTrace.cfg), so that a session can get through its conversation.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "app/outbound/mail.h"
#include "app/outbound/outbound.h"
#include "fake_tls.h"
#include "walk.h"

namespace ob = nexus::app::outbound;

namespace {

#if defined(OUTBOUND_WALK_MAIL)
constexpr bool kMail = true;
constexpr std::size_t kBound = 400;   // OutboundCallMailTrace.cfg Bound
#else
constexpr bool kMail = false;
constexpr std::size_t kBound = 3;     // OutboundCallTrace.cfg Bound
#endif
constexpr std::uint64_t kDeadline = 4;  // Deadline
constexpr std::size_t kMaxChunk = 3;  // MaxChunk
constexpr char kSecret[] = "walk-credential-0123456789-abcdefghijkl";

struct Model {
    std::string phase = "idle";
    bool handshook = false, pq_ok = false, secret_held = false, sent_any = false, sent_all = false;
    std::size_t received = 0;
    std::string outcome = "none";
    std::uint64_t now = 0;
    bool cancel_req = false, error_has_secret = false;
};

std::string record(const char* op, const Model& m) {
    return std::string("[op |-> \"") + op + "\", phase |-> \"" + m.phase + "\", handshook |-> " +
           walk::boolean(m.handshook) + ", pqOk |-> " + walk::boolean(m.pq_ok) + ", secretHeld |-> " +
           walk::boolean(m.secret_held) + ", sentAny |-> " + walk::boolean(m.sent_any) + ", sentAll |-> " +
           walk::boolean(m.sent_all) + ", received |-> " + std::to_string(m.received) + ", outcome |-> \"" +
           m.outcome + "\", now |-> " + std::to_string(m.now) + ", cancelReq |-> " + walk::boolean(m.cancel_req) +
           ", errorHasSecret |-> " + walk::boolean(m.error_has_secret) + "]";
}

std::string answer_with(std::size_t body_len, unsigned framing) {
    const std::string body = std::string("abcdef").substr(0, body_len);
    switch (framing) {
        case 0:
            return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        case 1: {
            std::string out = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
            for (std::size_t at = 0; at < body.size(); at += 2) {
                const std::string part = body.substr(at, 2);
                out += std::to_string(part.size()) + "\r\n" + part + "\r\n";
            }
            return out + "0\r\n\r\n";
        }
        default:
            return "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n" + body;
    }
}

// A scripted IMAP server for a list: greeting, LOGIN, EXAMINE, SEARCH and up to two FETCHes, each step able to fail.
std::string imap_answer(walk::Random& rng) {
    std::string out = rng.below(12) == 0 ? "* BYE busy\r\n" : "* OK ready\r\n";
    out += rng.below(10) == 0 ? "A1 NO [AUTHENTICATIONFAILED] no\r\n" : "A1 OK LOGIN\r\n";
    out += rng.below(12) == 0 ? "A2 NO no such folder\r\n" : "A2 OK [READ-ONLY] EXAMINE\r\n";
    const unsigned n = rng.below(3);
    out += "* SEARCH";
    for (unsigned i = 1; i <= n; ++i) out += " " + std::to_string(i);
    out += "\r\nA3 OK\r\n";
    for (unsigned i = 0; i < n; ++i) {
        const std::string hdr = "Subject: s" + std::to_string(i) + "\r\nFrom: a@b.org\r\n\r\n";
        out += "* " + std::to_string(i + 1) + " FETCH (UID " + std::to_string(n - i) + " FLAGS () RFC822.HEADER {" +
               std::to_string(hdr.size()) + "}\r\n" + hdr + ")\r\nA" + std::to_string(4 + i) + " OK\r\n";
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "keep-secret") {
        std::fprintf(stderr, "outbound_walk: unknown fault '%s'\n", args.faulty.c_str());
        return 2;
    }
    walk::Random rng(args.seed);
    std::vector<std::string> records;
    Model m;
    records.push_back(record("init", m));

    int calls = 0;
    while (static_cast<int>(records.size()) <= args.steps) {
        ++calls;
        m = Model{};
        records.push_back(record("begin", m));

        fake::Backend backend;
        fake::Secrets secrets;
        secrets.seat = "emma";
        secrets.name = "WALK_TOKEN";
        secrets.value = kSecret;
        std::uint64_t now = 0;
        std::atomic<bool> cancel{false};

        // The handshake.
        const unsigned hs = rng.below(20);
        if (hs == 0) backend.script.tls.kex = "X25519";
        else if (hs == 1) backend.script.tls.peer_verified = false;
        else if (hs == 2) backend.script.tls.cipher = "TLS_AES_128_GCM_SHA256";
        backend.script.connect_ok = rng.below(20) != 0;
        // The answer.
        backend.script.response = answer_with(rng.below(6), rng.below(3));
        std::vector<std::size_t> sizes;
        for (int i = 0; i < 5; ++i) sizes.push_back(1 + rng.below(static_cast<unsigned>(kMaxChunk)));
        backend.script.read_sizes = sizes;
        backend.script.write_max = 1 + rng.below(60);
        if (rng.below(30) == 0) {
            backend.script.read_io = ob::Io::failed;
            backend.script.read_error = "reset by peer";
        }
        // The call.
        ob::HttpsCall call;
        call.url = rng.below(25) == 0 ? "http://api.example/x" : "https://api.example/x";
        call.timeout_ms = kDeadline;
        call.max_response_bytes = kBound;
        const unsigned cred = rng.below(10);
        if (cred < 7) {
            ob::Credential c;
            c.seat = "emma";
            c.name = "WALK_TOKEN";
            c.prefix = "Bearer ";
            call.credential = c;
            if (cred == 0) secrets.fail_why = "secret 'WALK_TOKEN' not found in seat 'emma'";
        }
        // The environment, at the start of each backend operation.
        const unsigned tick_odds = 6 + rng.below(30);
        const unsigned cancel_odds = 40 + rng.below(80);
        backend.script.on_op = [&](const char*) {
            if (m.now < kDeadline && rng.below(tick_odds) == 0) {
                ++now;
                m.now = now;
                records.push_back(record("tick", m));
            }
            if (!m.cancel_req && rng.below(cancel_odds) == 0) {
                cancel.store(true);
                m.cancel_req = true;
                records.push_back(record("cancel_req", m));
            }
        };

        if (kMail) {
            backend.script.response = imap_answer(rng);
            secrets.name = "MOX_EMMA";
            if (cred == 0) secrets.fail_why = "secret 'MOX_EMMA' not found in seat 'emma'";
        }
        ob::HttpsClient client(backend, &secrets, [&now] { return now; });
        ob::MailClient mail(backend, &secrets, [&now] { return now; },
                            ob::MailEnv{[] { return std::int64_t{0}; }, [] { return std::string("w"); }, kBound, kDeadline});
        auto observe = [&](const ob::CallState& s) {
            m.phase = ob::phase_name(s.phase);
            m.handshook = s.handshook;
            m.pq_ok = s.pq_ok;
            m.secret_held = s.secret_held;
            m.sent_any = s.sent_any;
            m.sent_all = s.sent_all;
            m.received = s.received;
            m.outcome = s.phase == ob::Phase::done ? ob::outcome_name(s.outcome) : "none";
            m.error_has_secret = s.phase == ob::Phase::done && s.error.find(kSecret) != std::string::npos;
            Model shown = m;
            if (args.faulty == "keep-secret" && s.phase == ob::Phase::done && (kMail || call.credential)) {
                shown.secret_held = true;
            }
            records.push_back(record(s.step, shown));
        };
        client.set_observer(observe);
        mail.set_observer(observe);
        if (kMail) {
            ob::MailAccount account;
            account.seat = "emma";
            account.address = "emma@mail.example";
            account.host = rng.below(25) == 0 ? "bad host" : "mail.example";
            account.secret_name = "MOX_EMMA";
            ob::MailRequest req;
            req.action = "list";
            mail.run("emma", account, req, cancel);
            if (m.phase == "idle") {  // refused before dialling: the client takes no step at all
                backend.sent.wipe();
                continue;
            }
        } else {
            client.call(call, cancel);
        }
        if (m.phase != "done") {
            std::fprintf(stderr, "outbound_walk: call %d returned without a finish step\n", calls);
            return 1;
        }
        backend.sent.wipe();
    }
    std::printf("outbound_walk: seed %u, %d calls\n", args.seed, calls);
    return walk::write(args.out, "OutboundCallTraceData", records) ? 0 : 1;
}
