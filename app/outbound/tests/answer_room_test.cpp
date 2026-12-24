// Unit tests of the memory outbound answers share (app/outbound/answer_room.h). The program counts every byte it has
// from operator new, so what an answer costs is measured, not guessed: a mail or a JSON answer made to cost the most
// stays within what the room charges for it, and many at once stay within the room. No sockets, no real time but the
// room's own wake-ups.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/broker/json.h"
#include "app/outbound/answer_room.h"
#include "app/outbound/discord.h"
#include "app/outbound/mail.h"
#include "app/outbound/text.h"
#include "check.h"
#include "fake_tls.h"

namespace ob = nexus::app::outbound;

namespace {
std::atomic<std::size_t> g_live{0}, g_most{0};
constexpr std::size_t kHead = alignof(std::max_align_t);

void* counted(std::size_t n) {
    auto* p = static_cast<unsigned char*>(std::malloc(n + kHead));
    if (p == nullptr) throw std::bad_alloc();
    *reinterpret_cast<std::size_t*>(p) = n;
    const std::size_t live = g_live.fetch_add(n) + n;
    std::size_t most = g_most.load();
    while (live > most && !g_most.compare_exchange_weak(most, live)) {}
    return p + kHead;
}
void uncounted(void* p) noexcept {
    if (p == nullptr) return;
    auto* head = static_cast<unsigned char*>(p) - kHead;
    g_live.fetch_sub(*reinterpret_cast<std::size_t*>(head));
    std::free(head);
}
}  // namespace

void* operator new(std::size_t n) { return counted(n); }
void* operator new[](std::size_t n) { return counted(n); }
void operator delete(void* p) noexcept { uncounted(p); }
void operator delete[](void* p) noexcept { uncounted(p); }
void operator delete(void* p, std::size_t) noexcept { uncounted(p); }
void operator delete[](void* p, std::size_t) noexcept { uncounted(p); }

namespace {

constexpr char kPassword[] = "mox-password-0123456789-abcdefghij";
constexpr std::size_t kMiB = 1u << 20;

// The most taken at once while `work` runs, beyond what was taken before.
template <typename Work>
std::size_t most_during(Work&& work) {
    const std::size_t before = g_live.load();
    g_most.store(before);
    work();
    return g_most.load() - before;
}

std::string repeat(const std::string& unit, std::size_t bytes) {
    std::string out;
    out.reserve(bytes + unit.size());
    while (out.size() < bytes) out += unit;
    return out;
}

// Mails of about `n` bytes, each made to cost much more than it holds.
std::vector<std::pair<const char*, std::string>> costly_mails(std::size_t n) {
    const std::string multi = "Content-Type: multipart/mixed; boundary=b\r\n\r\n";
    return {
        {"plain", "Subject: x\r\n\r\n" + repeat("words and more words\r\n", n)},
        {"no characters", "Subject: x\r\n\r\n" + std::string(n, '\xFF')},
        {"no characters, HTML", "Content-Type: text/html\r\n\r\n" + std::string(n, '\xFF')},
        {"base64", "Content-Transfer-Encoding: base64\r\n\r\n" + repeat("////", n)},
        {"latin 1", "Content-Type: text/plain; charset=iso-8859-1\r\n\r\n" + std::string(n, '\xE9')},
        {"tags", "Content-Type: text/html\r\n\r\n" + repeat("<b>x", n)},
        {"headers", repeat("a:\n", n) + "\nbody"},
        {"one header", "Subject: " + repeat("a\r\n ", n) + "\r\n\r\nbody"},
        {"empty parts", multi + repeat("--b\n", n)},
        {"small parts", multi + repeat("--b\n\nx\n", n)},
        {"named parts", multi + repeat("--b\nContent-Type:a;name=b\n\n", n)},
        {"small parts of no known charset", multi + repeat("--b\nContent-Type:;charset=x\n\ny\n", n)},
        {"one header of no characters", "Subject: " + std::string(n, '\xFF') + "\r\n\r\nbody"},
        {"two halves", multi + "--b\n\n" + std::string(n / 2, '\xFF') + "\n--b\nContent-Type: text/html\n\n" +
                           std::string(n / 2, '\xFF') + "\n--b--\n"},
    };
}

// The same for a JSON answer.
void test_json_costs() {
    for (const std::string& unit : {std::string("0,"), std::string("[],"), std::string("{},"), std::string("\"\","),
                                    std::string("{\"\":0},"), std::string("[0],"), std::string("null,")}) {
        const std::string text = "[" + repeat(unit, kMiB) + "0]";
        bool ok = false;
        const std::size_t most = most_during([&] {
            const std::string body = ob::replace_invalid_utf8(text);
            nexus::app::broker::JsonValue v;
            std::string why;
            ok = nexus::app::broker::parse_json(body, v, why, false, 8 * kMiB, ob::kServiceJsonDepth);
        });
        CHECK(ok);
        CHECK_MSG(most <= ob::kJsonCostPerByte * text.size(),
                  unit + " " + std::to_string(most / (text.size() / 100)) + "% of its size");
    }
}

// Every connection is an IMAP server's whole answer, shared by all of them.
class SharedAnswer final : public ob::TlsBackend {
public:
    // What the IMAP server says, and the SMTP one.
    explicit SharedAnswer(std::string answer, std::string smtp = {}) : answer_(std::move(answer)), smtp_(std::move(smtp)) {}
    const char* name() const override { return "shared"; }
    std::unique_ptr<ob::TlsStream> connect(const ob::TlsDial& dial, std::string&) override {
        return std::make_unique<Stream>(dial.port == 465 ? smtp_ : answer_, dial.host);
    }
    std::unique_ptr<ob::TlsStream> connect_plain(const ob::TlsDial&, std::string& why) override {
        why = "not here";
        return nullptr;
    }

private:
    class Stream final : public ob::TlsStream {
    public:
        Stream(const std::string& answer, std::string host) : answer_(answer), host_(std::move(host)) {}
        void extend(std::uint64_t) override {}
        ob::PqTlsSessionInfo negotiated() const override {
            ob::PqTlsSessionInfo t = fake::hybrid_tls();
            t.verified_name = host_;
            return t;
        }
        ob::IoResult write(const std::uint8_t*, std::size_t size, std::uint64_t, const std::atomic<bool>&) override {
            return ob::IoResult{ob::Io::ok, size, {}};
        }
        ob::IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t, const std::atomic<bool>&) override {
            const std::size_t n = std::min(capacity, answer_.size() - at_);
            if (n == 0) return ob::IoResult{ob::Io::closed, 0, {}};
            std::copy_n(answer_.begin() + static_cast<std::ptrdiff_t>(at_), n, out);
            at_ += n;
            return ob::IoResult{ob::Io::ok, n, {}};
        }

    private:
        const std::string& answer_;
        std::string host_;
        std::size_t at_ = 0;
    };
    std::string answer_, smtp_;
};

class OnePassword final : public ob::SecretSource {
public:
    bool lease(std::string_view, std::string_view, nexus::app::vault::SecretBytes& out, std::string&) override {
        out.assign_utf8(kPassword);
        return true;
    }
};

std::string literal(const std::string& bytes) { return "{" + std::to_string(bytes.size()) + "}\r\n" + bytes; }

const std::string kLogin = "* OK ready\r\nA1 OK LOGIN\r\nA2 OK EXAMINE\r\n";

// The server's answers to a read by a client with a room: the size, then the mail.
std::string read_answers(const std::string& mail) {
    return kLogin + "* 1 FETCH (UID 5 RFC822.SIZE " + std::to_string(mail.size()) + ")\r\nA3 OK\r\n* 1 FETCH (UID 5 FLAGS () RFC822 " +
           literal(mail) + ")\r\nA4 OK\r\n";
}

ob::MailAccount account(const std::string& ai) {
    ob::MailAccount a;
    a.seat = ai;
    a.address = ai + "@mail.example";
    a.host = "mail.example";
    a.secret_name = "MOX_X";
    a.imap_port = 993;
    a.smtp_port = 465;
    return a;
}

ob::MailRequest request(const std::string& action) {
    ob::MailRequest r;
    r.action = action;
    if (action != "list") r.uid = "5";
    if (action == "reply") r.body = "yes";
    return r;
}

ob::MailEnv env_with(ob::AnswerRoom* room) {
    ob::MailEnv env{[] { return std::int64_t{0}; }, [] { return std::string("t"); }};
    env.room = room;
    return env;
}

// What a whole read, list or reply takes, over mails made to cost the most, is within what the room is asked for. Catches
// a copy more of the text, a list of small things (headers, parts, addresses) many times the mail's size, and what is
// still kept after the room was given back, a reply's own message while it is sent among it.
void test_mail_costs() {
    constexpr std::size_t kSize = 2 * kMiB;
    constexpr std::size_t kSession = kMiB / 4;  // the connection's buffers, and what a small answer costs
    OnePassword password;
    const std::atomic<bool> cancel{false};
    const auto cost_of = [&](const std::string& what, const std::string& answers, std::size_t bytes, std::size_t each,
                             std::size_t recipients = 0) {
        SharedAnswer server(answers, "220 hi\r\n250-here\r\n250 AUTH PLAIN\r\n235 in\r\n250 from\r\n" +
                                         repeat("250 to\r\n", recipients * 8) + "354 go\r\n250 taken\r\n");
        ob::AnswerRoom room(1024 * kMiB);
        const ob::MailClient client(server, &password, [] { return std::uint64_t{0}; }, env_with(&room));
        const std::string action = what.substr(0, what.find(' '));
        ob::MailAnswer answer;
        const std::size_t most = most_during([&] { answer = client.run("emma", account("emma"), request(action), cancel); });
        CHECK_MSG(answer.outcome == ob::Outcome::ok, what + ": " + answer.error);
        CHECK_MSG(most <= each * bytes + kSession, what + ": " + std::to_string(most / (bytes / 100)) + "% of its size");
        CHECK_MSG(room.most_held() >= each * bytes, what + " asked for " + std::to_string(room.most_held()));
        CHECK(room.held() == 0);
    };
    for (const auto& [name, raw] : costly_mails(kSize)) cost_of("read " + std::string(name), read_answers(raw), raw.size(), ob::kMailCostPerByte);
    const std::string big(kSize, '\xFF');
    for (const std::string& header :
         {"From: a@b.c\r\nReferences: " + big, "From: a@b.c\r\nSubject: " + big, "Reply-To: " + repeat("a@b.c,", kSize),
          "From: a@b.c\r\nReferences: " + repeat("<a@b> ", kSize)}) {
        const std::string raw = header + "\r\n\r\n";
        cost_of("reply " + header.substr(0, 30), kLogin + "* 1 FETCH (UID 5 RFC822.HEADER " + literal(raw) + ")\r\nA3 OK\r\n",
                raw.size(), ob::kReplyCostPerByte, header[0] == 'R' ? (kSize + 5) / 6 : 1);
    }
    // A list of many: each header's room is for one at a time, and what is kept of all is what the answer can show.
    std::string answers = kLogin + "* SEARCH 1 2 3 4 5 6 7 8\r\nA3 OK\r\n";
    const std::string raw = "From: a@b.c\r\nSubject: " + big + "\r\n\r\n";
    for (int i = 0; i < 8; ++i) answers += "* 1 FETCH (FLAGS () RFC822.HEADER " + literal(raw) + ")\r\nA" + std::to_string(4 + i) + " OK\r\n";
    cost_of("list", answers, raw.size(), ob::kMailCostPerByte);
}

// Many reads of one costly mail at once: every one is answered, though most wait longer than a call may take, and all of
// them together take the room and a little for each, not each its own cost. Catches a read that does not ask, one
// refused or timed out for waiting, and room never given back.
void test_many_reads() {
    constexpr int kReads = 128;
    constexpr std::size_t kMail = 2 * kMiB, kRoom = 64 * kMiB;
    const std::string mail = "Subject: big\r\n\r\n" + std::string(kMail, '\xFF');
    SharedAnswer server(read_answers(mail));
    OnePassword password;
    ob::AnswerRoom room(kRoom);
    std::atomic<std::uint64_t> clock{0};  // every look at it is 2 ms later
    const ob::MailClient client(server, &password, [&] { return clock += 2; }, env_with(&room));
    const std::atomic<bool> cancel{false};
    std::atomic<int> answered{0};
    std::vector<std::thread> threads;
    threads.reserve(kReads);
    const std::size_t most = most_during([&] {
        for (int i = 0; i < kReads; ++i) {
            threads.emplace_back([&, i] {
                const std::string ai = i % 8 == 0 ? "ada" : "emma";
                const ob::MailAnswer a = client.run(ai, account(ai), request("read"), cancel);
                if (a.outcome == ob::Outcome::ok && a.text.find("Subject: big") != std::string::npos) ++answered;
            });
        }
        for (std::thread& t : threads) t.join();
    });
    CHECK_MSG(answered == kReads, std::to_string(answered));
    CHECK(clock > ob::kMailTimeoutMs);  // else no read could have run out of time
    CHECK_MSG(most <= kRoom + kReads * ob::kSmallAnswerCost, std::to_string(most / kMiB) + " MiB at once");
    CHECK(room.most_held() <= kRoom && room.held() == 0);
}

// A message Discord has taken is told as sent, however long its answer waits to be read. Catches one told as timed out,
// which an AI would send again.
void test_sent_is_sent() {
    fake::Backend backend;
    backend.script.responses = {fake::ok_response(R"({"id":"7","bot":true})"),
                                fake::ok_response(R"({"id":"41","content":")" + std::string(4000, 'x') + "\"}")};
    fake::Secrets token;
    token.name = "DISCORD_EMMA";
    token.value = kPassword;
    ob::AnswerRoom room(kMiB);
    ob::AnswerRoom::Hold others;
    CHECK(room.take(others, "ada", 2 * kMiB, 1, [] { return false; }));
    std::atomic<std::uint64_t> clock{0};
    const ob::DiscordClient client(backend, &token, [&] { return clock.load(); }, &room);
    ob::DiscordAccount bot;
    bot.seat = "emma";
    bot.secret_name = "DISCORD_EMMA";
    ob::DiscordRequest send;
    send.action = "send";
    send.channel_id = "21";
    send.text = "hello";
    const std::atomic<bool> cancel{false};
    ob::DiscordAnswer answer;
    std::thread caller([&] { answer = client.run(bot, send, cancel); });
    while (!room.waiting()) std::this_thread::yield();
    clock = 10 * ob::kDiscordTimeoutMs;
    others.give_back();
    caller.join();
    CHECK_MSG(answer.text == "Sent message 41 to channel 21.", answer.text + answer.error);
}

// AIs alternate though each answer fills the room: one that asked for hundreds does not hold up one that asks after it.
void test_turns() {
    ob::RoomQueue queue(10);
    for (std::uint64_t id = 1; id <= 100; ++id) queue.ask(id, "emma", 50);
    queue.ask(101, "ada", 50);
    queue.ask(102, "ivy", 3);
    CHECK(queue.holds(1) && queue.waits(101));
    queue.leave(1);
    CHECK(queue.holds(101) && queue.waits(2));
    queue.leave(101);
    CHECK(queue.holds(102) && queue.waits(2));
    queue.leave(102);
    CHECK(queue.holds(2));
}

// Waiting: one that is cancelled or out of time leaves, one larger than the room is read alone, small ones do not ask.
void test_waiting() {
    ob::AnswerRoom room(10 * kMiB);
    const auto never = [] { return false; };
    ob::AnswerRoom::Hold a, b, c;
    CHECK(room.take(a, "emma", 6 * kMiB, 1, never) && room.held() == 6 * kMiB);
    CHECK(!room.take(b, "ada", 6 * kMiB, 1, [] { return true; }));
    CHECK(room.take(b, "ada", ob::kSmallAnswerCost, 1, [] { return true; }) && room.held() == 6 * kMiB);
    // Asking again gives back what was held first: a call that waited with room held could wait for itself.
    CHECK(room.take(a, "emma", 9 * kMiB, 1, never) && room.held() == 9 * kMiB);
    std::atomic<bool> in{false};
    std::thread larger([&] { in = room.take(c, "ada", SIZE_MAX, 8, never); });
    a.give_back();
    larger.join();
    CHECK(in && room.held() == SIZE_MAX);
    c.give_back();
    CHECK(room.held() == 0);
}

}  // namespace

int main() {
    test_mail_costs();
    test_json_costs();
    test_turns();
    test_waiting();
    test_many_reads();
    test_sent_is_sent();
    return check::finish("answer_room_test");
}
