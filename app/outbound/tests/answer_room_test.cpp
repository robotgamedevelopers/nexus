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
#include "app/outbound/mail.h"
#include "app/outbound/mime.h"
#include "app/outbound/text.h"
#include "check.h"
#include "fake_tls.h"

namespace ob = nexus::app::outbound;
namespace mime = nexus::app::outbound::mime;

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
        {"two halves", multi + "--b\n\n" + std::string(n / 2, '\xFF') + "\n--b\nContent-Type: text/html\n\n" +
                           std::string(n / 2, '\xFF') + "\n--b--\n"},
    };
}

// What reading a mail takes is within what the room is asked for. Catches a copy more of the text, or a list of small
// things (headers, parts) many times the mail's size.
void test_mail_costs() {
    constexpr std::size_t kSize = 2 * kMiB;
    for (const auto& [name, raw] : costly_mails(kSize)) {
        std::string literal = raw;  // the session's own copy, counted in the cost
        std::size_t shown = 0;
        const std::size_t most = most_during([&] {
            const mime::Message m = mime::parse(literal);
            const mime::Body b = mime::extract_body(m);
            shown = b.text.size() + b.attachments.size();
        });
        const std::size_t cost = most + literal.size();
        CHECK_MSG(cost <= ob::kMailCostPerByte * raw.size(),
                  std::string(name) + ": " + std::to_string(cost / (raw.size() / 100)) + "% of its size");
        CHECK(shown > 0 || std::string(name) == "headers" || std::string(name) == "empty parts");
    }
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
    explicit SharedAnswer(std::string answer) : answer_(std::move(answer)) {}
    const char* name() const override { return "shared"; }
    std::unique_ptr<ob::TlsStream> connect(const ob::TlsDial& dial, std::string&) override {
        return std::make_unique<Stream>(answer_, dial.host);
    }
    std::unique_ptr<ob::TlsStream> connect_plain(const ob::TlsDial&, std::string& why) override {
        why = "not here";
        return nullptr;
    }

private:
    class Stream final : public ob::TlsStream {
    public:
        Stream(const std::string& answer, std::string host) : answer_(answer), host_(std::move(host)) {}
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
    std::string answer_;
};

class OnePassword final : public ob::SecretSource {
public:
    bool lease(std::string_view, std::string_view, nexus::app::vault::SecretBytes& out, std::string&) override {
        out.assign_utf8(kPassword);
        return true;
    }
};

// Many reads of one costly mail at once: every one is answered, and all of them together take the room and a little for
// each, not each its own cost. Catches a read that does not ask, one refused, and room never given back.
void test_many_reads() {
    constexpr int kReads = 128;
    constexpr std::size_t kMail = 2 * kMiB, kRoom = 64 * kMiB;
    const std::string mail = "Subject: big\r\n\r\n" + std::string(kMail, '\xFF');
    SharedAnswer server("* OK ready\r\nA1 OK LOGIN\r\nA2 OK EXAMINE\r\n* 1 FETCH (UID 5 FLAGS () RFC822 {" +
                        std::to_string(mail.size()) + "}\r\n" + mail + ")\r\nA3 OK\r\n");
    OnePassword password;
    ob::AnswerRoom room(kRoom);
    ob::MailEnv env{[] { return std::int64_t{0}; }, [] { return std::string("t"); }};
    env.room = &room;
    const ob::MailClient client(server, &password, [] { return std::uint64_t{0}; }, env);
    const std::atomic<bool> cancel{false};
    std::atomic<int> answered{0};
    std::vector<std::thread> threads;
    threads.reserve(kReads);
    const std::size_t most = most_during([&] {
        for (int i = 0; i < kReads; ++i) {
            threads.emplace_back([&, i] {
                ob::MailAccount account;
                account.seat = i % 8 == 0 ? "ada" : "emma";
                account.address = account.seat + "@mail.example";
                account.host = "mail.example";
                account.secret_name = "MOX_X";
                account.imap_port = 993;
                account.smtp_port = 465;
                ob::MailRequest req;
                req.action = "read";
                req.uid = "5";
                const ob::MailAnswer a = client.run(account.seat, account, req, cancel);
                if (a.outcome == ob::Outcome::ok && a.text.find("Subject: big") != std::string::npos) ++answered;
            });
        }
        for (std::thread& t : threads) t.join();
    });
    CHECK_MSG(answered == kReads, std::to_string(answered));
    CHECK_MSG(most <= kRoom + kReads * ob::kSmallAnswerCost, std::to_string(most / kMiB) + " MiB at once");
    CHECK(room.most_held() <= kRoom && room.most_held() >= 2 * ob::kMailCostPerByte * kMail);
    CHECK(room.held() == 0);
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
    test_waiting();
    test_many_reads();
    return check::finish("answer_room_test");
}
