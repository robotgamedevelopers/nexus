// The trace walk of models/ClaudeRenewal.tla over the real renewal (app/engine/claude_renewer.h): seeded runs of
// renew_claude_sign_in with the real vault store on disk and the real HTTPS endpoint over a fake provider, cut at any
// step, with sign-ins, starts and time between them. Each record is the op and what the vault, the lock and the
// provider hold after it.
//   claude_renewal_walk SEED STEPS OUT.tla [--faulty-forget-journal]
#include "app/outbound/tests/walk.h"
#include "claude_renewal_rig.h"

#include <cstdio>
#include <stdexcept>

namespace {

using namespace renewal_rig;
using engine::RenewalOutcome;
using R = RenewalOutcome;

struct Cut {};  // the server ends here

class Walk {
public:
    Walk(std::uint32_t seed, std::string faulty) : random_(seed), faulty_(std::move(faulty)), vault_("walk-vault/vault") {
        if (!vault_.ok || !vault_.put("emma", name_, record_of(1, now_))) throw std::runtime_error("no vault");
        obtained_ = now_;
        emit("init");
    }

    void one() {
        switch (random_.below(8)) {
            case 0: return tick();
            case 1:
            case 2: return start();
            case 3: return end();
            case 4: if (random_.below(4) == 0) return sign_in(); return;
            case 5: if (random_.below(8) == 0) return provider_ends(); return;
            default: return run();
        }
    }
    std::vector<std::string> records;

private:
    void emit(const std::string& op, const std::string& more = {}) {
        const std::string held = vault_.get("emma", name_);
        engine::ClaudeSignIn got;
        std::string why;
        if (!engine::read_claude_sign_in(vault::SecretBytes(std::string_view(held)), got, why)) {
            throw std::runtime_error("the vault holds no record after " + op + ": " + why);
        }
        const std::string refresh(got.refresh_token.view_utf8());
        const int grant = std::atoi(refresh.c_str() + std::string("made-up-refresh-token-number-").size());
        std::string live;
        for (const int g : wire_.provider.live) live += (live.empty() ? "" : ", ") + std::to_string(g);
        records.push_back("[op |-> \"" + op + "\", store |-> " + std::to_string(grant) + ", phase |-> \"" +
                          std::string(engine::renewal_phase_name(got.phase)) + "\", age |-> \"" + age(got) +
                          "\", live |-> {" + live + "}, minted |-> " + std::to_string(wire_.provider.minted) +
                          ", locked |-> " + walk::boolean(vault_.locked()) + ", turn |-> " + std::to_string(turn_) +
                          ", out |-> \"" + out_ + "\"" + more + "]");
    }
    std::string age(const engine::ClaudeSignIn& in) const {
        if (now_ >= in.expires_at_ms - 60000.0) return "ended";
        return now_ >= *in.obtained_at_ms + (in.expires_at_ms - *in.obtained_at_ms) / 2 ? "due" : "fresh";
    }
    double life_end() const { return obtained_ + kLifeMs; }

    void tick() {
        if (now_ >= life_end() - 60000.0) return;
        now_ = now_ < obtained_ + kLifeMs / 2 ? obtained_ + kLifeMs / 2 + random_.below(1000) : life_end() - random_.below(60000);
        out_ = "none";
        emit("tick");
    }
    void start() {
        if (turn_ != 0) return;
        engine::ClaudeSignIn got;
        std::string why;
        const std::string held = vault_.get("emma", name_);
        if (!engine::read_claude_sign_in(vault::SecretBytes(std::string_view(held)), got, why)) throw std::runtime_error(why);
        switch (engine::claude_access(got, now_)) {
            case engine::ClaudeAccess::token: {
                const std::string access(got.access_token.view_utf8());
                turn_ = std::atoi(access.c_str() + std::string("made-up-access-token-number-").size());
                out_ = "token";
                break;
            }
            case engine::ClaudeAccess::wait: out_ = "wait"; break;
            case engine::ClaudeAccess::sign_in: out_ = "sign-in"; break;
        }
        emit("start");
    }
    void end() {
        if (turn_ == 0) return;
        turn_ = 0;
        out_ = "none";
        emit("end");
    }
    void sign_in() {
        const int grant = ++wire_.provider.minted;
        wire_.provider.live.insert(grant);
        std::string why;
        const std::string made = record_of(grant, now_);
        if (!engine::store_claude_sign_in(vault_.where(), vault::SecretBytes(std::string_view(made)), {}, why)) {
            throw std::runtime_error("sign-in not stored: " + why);
        }
        obtained_ = now_;
        out_ = "none";
        emit("sign-in");
    }
    void provider_ends() {
        if (wire_.provider.live.empty()) return;
        wire_.provider.live.clear();
        out_ = "none";
        emit("ends");
    }

    // Between two steps of a run: the running work may end, another server may try, the server may end. (A run takes
    // seconds: the token it stores is as old as the moment it began.)
    void between(bool may_cut) {
        if (random_.below(6) == 0) end();
        if (random_.below(6) == 0) {
            engine::HttpsTokenEndpoint other(other_wire_.backend, [] { return std::uint64_t{0}; });
            engine::VaultClaudeSignInStore store(vault_.where(), {});
            const std::atomic<bool> never{false};
            const auto r = engine::renew_claude_sign_in({store, other, settings(), {}}, {false, true, now_}, never);
            if (r.outcome != R::deferred || other_wire_.backend.connects != 0) {
                throw std::runtime_error("a second server ran beside the first");
            }
        }
        if (may_cut && random_.below(8) == 0) throw Cut{};
    }
    static std::function<std::optional<drivers::claude_renewal::OAuthSettings>()> settings() {
        return [] { return drivers::claude_renewal::read_claude_oauth_settings(kCli); };
    }

    void run() {
        const bool forced = random_.below(3) == 0;
        const bool never_connects = random_.below(8) == 0;
        const unsigned mood = random_.below(8);
        wire_.provider.mood = mood < 4 ? Provider::Mood::grant : mood == 4 ? Provider::Mood::garbage
                              : mood == 5 ? Provider::Mood::lost : Provider::Mood::busy;
        if (mood == 7) wire_.provider.mood = Provider::Mood::grant;
        wire_.backend.script.connect_ok = !never_connects;
        // A disk that takes no write: from the start, or from the answer on.
        const unsigned disk = random_.below(16);
        const auto fail_disk = [&] {
            // No write at all, or one that lands and whose directory cannot be synced.
            const auto fails = random_.below(2) == 0 ? vault::fs::FsOp::write_temp : vault::fs::FsOp::sync_dir;
            vault::fs::set_fault_hook_for_test([fails](vault::fs::FsOp op, const std::string&) {
                return op == fails
                           ? vault::Status::fail(vault::ErrorCode::io_error, "no space left (made up)")
                           : vault::Status::success();
            });
        };
        wire_.on_answered = [&] {
            out_ = "none";
            emit(wire_.provider.said == Provider::Said::busy ? "refuse" : "send");
            if (disk == 1) fail_disk();
            between(true);
        };
        bool journalled = false;
        bool replied = false;
        RenewalPhase before = RenewalPhase::rest;
        const auto step = [&](std::string_view name) {
            out_ = "none";
            if (name == "lock") {
                emit("lock", ", forced |-> " + walk::boolean(forced));
                if (disk == 0) fail_disk();
            } else if (name == "journal") {
                journalled = true;
                emit("journal");
            } else if (name == "reply") {
                replied = true;
                emit("reply");
            } else if (name == "save") {
                obtained_ = asked_at_;
                emit("save");
            } else {
                return;  // lost, revoke and clear end the run: recorded as it returns
            }
            between(true);
        };
        engine::ClaudeSignIn was;
        std::string why;
        const std::string held = vault_.get("emma", name_);
        (void)engine::read_claude_sign_in(vault::SecretBytes(std::string_view(held)), was, why);
        before = was.phase;
        asked_at_ = now_;
        std::string op;
        try {
            // The store ends with the run, and its lock with it, before the end is recorded.
            engine::RenewalResult r;
            {
                engine::VaultClaudeSignInStore store(vault_.where(), {});
                engine::HttpsTokenEndpoint endpoint(wire_.backend, [] { return std::uint64_t{0}; });
                const std::atomic<bool> never{false};
                r = engine::renew_claude_sign_in({store, endpoint, settings(), step}, {turn_ != 0, forced, now_}, never);
            }
            out_ = engine::renewal_outcome_name(r.outcome);
            if (!journalled) {
                op = r.outcome == R::not_due ? "not-due" : r.outcome == R::deferred ? "never" : "held";
            } else if (r.outcome == R::renewed) {
                op = "renewed";
            } else if (!replied || wire_.provider.said == Provider::Said::grant) {
                op = "lost";
            } else {
                op = wire_.provider.said == Provider::Said::dead ? "revoked" : "refused";
            }
        } catch (const Cut&) {
            out_ = "crash";
            op = "crash";
        }
        vault::fs::set_fault_hook_for_test({});
        if (faulty_ == "forget-journal" && op == "lost" && before == RenewalPhase::rest) {
            // The reversed walk: a lost answer taken for a request that never left.
            (void)vault_.put("emma", name_, held);
        }
        emit(op);
    }

    walk::Random random_;
    std::string faulty_;
    Vault vault_;
    Wire wire_;
    Wire other_wire_;
    const std::string name_ = engine::verified_claude_secret_name("work");
    double now_ = 1.8e12;
    double obtained_ = 0;
    double asked_at_ = 0;
    int turn_ = 0;
    std::string out_ = "none";
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    try {
        Walk w(args.seed, args.faulty);
        while (static_cast<int>(w.records.size()) <= args.steps) w.one();
        return walk::write(args.out, "ClaudeRenewalTraceData", w.records) ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "claude_renewal_walk: %s\n", e.what());
        return 1;
    }
}
