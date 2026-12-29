// The usage book's trace walk (models/UsageBookTrace.tla): a seeded walk over the real UsageBook on an in-memory
// store, closed and opened again at each restart, recording the book's own state after every step for TLC to check
// against models/UsageBook.tla. Each step is one driver event: the operation, then one flush, and whether that flush
// committed. The book runs at the model's bound (3 windows) through its max_windows argument. accounts.json names the
// account under one of two logins (two Claude emails), and Grok's live counts come and are replaced or kept by a done.
//
//   usage_book_walk <seed> <steps> <out.tla> [--faulty-restartwipe]
//
// --faulty-restartwipe opens each restart on a new, empty store: v1's book, kept in memory only. The model must
// refuse that trace (TraceMatches).
#include "usage_book.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

constexpr unsigned kCap = 3;
constexpr unsigned kMaxTok = 2;
constexpr unsigned kMaxRestarts = 1;
constexpr int kNone = 1000; // the model's None
const char* const kAccount = "acct";
const char* const kAccountApi = "api";
const char* const kSession = "s.1";
const int kPcts[] = {0, 50, 100};

// The model's windows: 0 the mark, 1 weekly, 2 weekly Fable, 3 short, 4 hourly Fable.
struct WindowId {
    unsigned minutes;
    const char* model;
};
const WindowId kWindows[] = {{0, ""}, {10080, ""}, {10080, "Fable"}, {300, ""}, {60, "Fable"}};

struct Record {
    std::string op;
    int w = 0, p = 0, a = kNone, b = kNone, c = kNone, n = 0, l = 0;
    int login = 0;
    bool f = false;
    bool wrote = false;
    int win[5] = {kNone, kNone, kNone, kNone, kNone};
    bool fb = false;
    unsigned tok = 0;
    bool saw = false;
    int lf = kNone, lo = kNone;
};

class Walk {
public:
    Walk(std::uint64_t seed, bool restartwipe) : rng_(seed), restartwipe_(restartwipe) { open(); }

    void run(int steps) {
        for (int k = 0; k < steps; ++k) step();
    }
    const std::vector<Record>& records() const { return recs_; }

private:
    void open() {
        book_.reset();
        store_.reset();
        const std::string dir = restartwipe_ ? "book" + std::to_string(opens_) : "book";
        ++opens_;
        if (!st::Store::open(fs_, dir, st::OpenOptions{}, store_).is_ok()) {
            std::fprintf(stderr, "usage_book_walk: cannot open the store\n");
            std::exit(1);
        }
        book_ = std::make_unique<UsageBook>(*store_, kCap);
        must(book_->load());
    }

    // The model's logins 1 and 2: two Claude emails.
    static std::string login_of(int l) {
        return UsageBook::login_key("claude", l == 1 ? "one@example.test" : "two@example.test");
    }
    static int login_id(const std::string& key) {
        if (key.empty()) return 0;
        return key == login_of(1) ? 1 : key == login_of(2) ? 2 : -1;
    }

    int pick(int n) { return static_cast<int>(rng_() % static_cast<std::uint64_t>(n)); }
    int pct() { return kPcts[pick(3)]; }
    int pct_or_none() { return pick(4) == 3 ? kNone : pct(); }
    static int as_arg(int v) { return v == kNone ? -1 : v; }

    static void must(const Status& s) {
        if (!s.is_ok()) {
            std::fprintf(stderr, "usage_book_walk: a step was refused: %s\n", s.message().c_str());
            std::exit(1);
        }
    }

    void step() {
        Record r;
        const unsigned tok_now = observed_tok();
        for (;;) {
            switch (pick(12)) {
                case 0:
                case 1: {
                    r.op = "report";
                    r.w = 1 + pick(4);
                    r.p = pct();
                    must(book_->report_quota(kAccount, true, kWindows[r.w].minutes, static_cast<unsigned>(r.p),
                                             kWindows[r.w].model, ++now_));
                    break;
                }
                case 8: {
                    // The same reading of an API-billed account: nothing is kept.
                    r.op = "api";
                    r.w = pick(5);
                    r.p = pct();
                    must(book_->report_quota(kAccountApi, false, kWindows[r.w].minutes, static_cast<unsigned>(r.p),
                                             kWindows[r.w].model, ++now_));
                    break;
                }
                case 2:
                    r.op = "limit";
                    must(book_->limit_reached(kAccount, true, ++now_));
                    break;
                case 3:
                    r.op = pick(2) == 0 ? "answered" : "forget";
                    must(r.op == "answered" ? book_->answered(kAccount) : book_->forget(kAccount));
                    break;
                case 4:
                    r.op = "verified";
                    r.a = pct_or_none();
                    r.b = pct_or_none();
                    r.c = pct_or_none();
                    r.f = pick(4) == 0;
                    must(book_->set_verified(kAccount, true, as_arg(r.a), as_arg(r.b), as_arg(r.c), r.f, ++now_));
                    break;
                case 5: {
                    r.op = "usage";
                    r.n = 1 + pick(2);
                    proto::Usage u;
                    u.input = static_cast<std::uint64_t>(r.n);
                    must(book_->session_totals(kSession, kAccount, u, std::nullopt));
                    break;
                }
                case 6: {
                    // A done with the turn's own count, or none (0): then the live counts stand. None is sent both
                    // ways a harness says it: no usage, and a usage with no token in it.
                    r.n = pick(3);
                    const unsigned counted = r.n > 0 ? static_cast<unsigned>(r.n) : live_;
                    if (tok_now + counted > kMaxTok) continue; // the model's bound
                    r.op = "done";
                    std::optional<proto::Usage> u;
                    if (r.n > 0) {
                        u = proto::Usage{};
                        u->input = static_cast<std::uint64_t>(r.n);
                    } else if (pick(2) == 0) {
                        u = proto::Usage{};
                    }
                    must(book_->turn_done(kSession, kAccount, u, std::nullopt));
                    live_ = 0;
                    break;
                }
                case 7:
                    r.op = "clear";
                    must(book_->session_cleared(kSession));
                    live_ = 0;
                    break;
                case 10:
                    r.op = "setknown";
                    r.l = 1 + pick(2);
                    must(book_->set_known_accounts({{kAccount, login_of(r.l)}, {kAccountApi, "codex"}}));
                    break;
                case 11: {
                    // Grok's response_completed: live counts, in memory only.
                    r.n = 1 + pick(2);
                    if (live_ + static_cast<unsigned>(r.n) > kMaxTok) continue; // the model's bound
                    r.op = "live";
                    proto::Usage u;
                    u.input = static_cast<std::uint64_t>(r.n);
                    must(book_->session_live(kSession, kAccount, u));
                    live_ += static_cast<unsigned>(r.n);
                    break;
                }
                default:
                    // A restart, while the model allows one; a faulty walk restarts only with something kept, so
                    // that what it loses shows.
                    if (restarts_ >= kMaxRestarts) continue;
                    if (restartwipe_ && !book_->account(kAccount).has_value()) continue;
                    r.op = "restart";
                    ++restarts_;
                    live_ = 0;
                    open();
                    break;
            }
            break;
        }
        if (r.op != "restart") {
            const std::uint64_t before = book_->commits();
            must(book_->flush());
            r.wrote = book_->commits() != before;
        }
        observe(r);
        recs_.push_back(r);
    }

    unsigned observed_tok() const {
        auto s = book_->session(kSession);
        return s ? static_cast<unsigned>(s->input_tokens) : 0u;
    }

    static int left(const std::optional<unsigned>& v) { return v ? static_cast<int>(*v) : kNone; }

    void observe(Record& r) const {
        if (auto u = book_->account(kAccount)) {
            r.fb = u->fallback_credits;
            r.login = login_id(u->login);
            for (const auto& w : u->windows) {
                for (int id = 0; id < 5; ++id) {
                    if (kWindows[id].minutes == w.minutes && w.model == kWindows[id].model) {
                        r.win[id] = static_cast<int>(w.used_percent);
                    }
                }
            }
            r.lf = left(usage_least_left(*u, "claude-fable-5", Harness::Claude));
            r.lo = left(usage_least_left(*u, "claude-opus-5-5", Harness::Claude));
        }
        if (auto s = book_->session(kSession)) {
            r.tok = static_cast<unsigned>(s->input_tokens);
            r.saw = s->saw_session_tokens;
        }
    }

    std::mt19937_64 rng_;
    bool restartwipe_;
    st::MemFs fs_;
    std::unique_ptr<st::Store> store_;
    std::unique_ptr<UsageBook> book_;
    std::uint64_t now_ = 0;
    unsigned opens_ = 0;
    unsigned restarts_ = 0;
    unsigned live_ = 0; // the live counts the walk has given since the last done (the model's bound)
    std::vector<Record> recs_;
};

const char* tf(bool b) { return b ? "TRUE" : "FALSE"; }

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <seed> <steps> <out.tla> [--faulty-restartwipe]\n", argv[0]);
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const std::string out = argv[3];
    bool restartwipe = false;
    for (int i = 4; i < argc; ++i) {
        if (std::string(argv[i]) == "--faulty-restartwipe") {
            restartwipe = true;
        } else {
            std::fprintf(stderr, "usage_book_walk: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    Walk walk(seed, restartwipe);
    walk.run(steps);
    std::ofstream f(out);
    f << "------------------------- MODULE UsageBookTraceData -------------------------\n"
         "\\* Written by app/drivers/tests/usage_book_walk.cpp: a trace of the C++ usage book, for UsageBookTrace.tla.\n"
         "EXTENDS TLC\n";
    f << "TraceCap == " << kCap << "\nTracePcts == {0, 50, 100}\nTraceToks == {1, 2}\nTraceMaxTok == " << kMaxTok
      << "\nTraceMaxRestarts == " << kMaxRestarts << "\nTraceLogins == {1, 2}\nTrace == <<\n";
    const auto& recs = walk.records();
    for (std::size_t i = 0; i < recs.size(); ++i) {
        const Record& r = recs[i];
        f << "    [op |-> \"" << r.op << "\", w |-> " << r.w << ", p |-> " << r.p << ", a |-> " << r.a
          << ", b |-> " << r.b << ", c |-> " << r.c << ", f |-> " << tf(r.f) << ", n |-> " << r.n << ", l |-> " << r.l << ", login |-> " << r.login << ", win |-> (";
        for (int id = 0; id < 5; ++id) f << (id ? " @@ " : "") << id << " :> " << r.win[id];
        f << "), wrote |-> " << tf(r.wrote) << ", fb |-> " << tf(r.fb) << ", tok |-> " << r.tok << ", saw |-> " << tf(r.saw) << ", lf |-> " << r.lf
          << ", lo |-> " << r.lo << "]" << (i + 1 < recs.size() ? ",\n" : "\n");
    }
    f << ">>\n=============================================================================\n";
    f.close();
    std::printf("{\"faulty\": \"%s\"}\nrecords %zu\n", restartwipe ? "restartwipe" : "", recs.size());
    return 0;
}
