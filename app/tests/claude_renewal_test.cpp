// Renewing a Claude account's verified sign-in (app/engine/claude_renewer.h, claude_grant.h), case by case as v1.0.80's
// tests/server/claude_auth_renewal_test.py: a fake provider that rotates refresh tokens and ends a login on a reuse, a
// real vault on disk, the real HTTPS client over a fake TLS backend. No socket, no real account, no real time.
#include "app/outbound/tests/check.h"
#include "claude_renewal_rig.h"

#include <cstdio>

namespace {

using namespace renewal_rig;
using R = engine::RenewalOutcome;
using Mood = Provider::Mood;

const std::string kName = "ACCT_WORK_VERIFIED_CLAUDE_JSON";
constexpr double kStart = 1.8e12;
constexpr double kHour = 3600.0 * 1000.0;

struct Rig {
    Vault vault{"vaults/v/vault"};
    Wire wire;
    double now = kStart;
    int pauses = 0;
    std::string cli = kCli;
    std::string cut_at;                       // the server ends at this step
    std::function<void(std::string_view)> at_step;
    std::atomic<bool> cancel{false};
    std::string why;
    std::vector<std::string> steps;

    Rig() {
        CHECK(vault.ok);
        CHECK(vault.put("emma", kName, record_of(1, kStart)));
    }
    struct Cut {};

    engine::RenewalResult run(bool busy = false, bool forced = false) {
        steps.clear();
        engine::VaultClaudeSignInStore store(vault.where(), [this] { ++pauses; });
        engine::HttpsTokenEndpoint endpoint(wire.backend, [] { return std::uint64_t{0}; });
        return engine::renew_claude_sign_in(
            {store, endpoint, [this] { return drivers::claude_renewal::read_claude_oauth_settings(cli); },
             [this](std::string_view s) {
                 steps.emplace_back(s);
                 if (at_step) at_step(s);
                 if (s == cut_at) throw Cut{};
             }},
            {busy, forced, now}, cancel);
    }
    R outcome(bool busy = false, bool forced = false) {
        auto r = run(busy, forced);
        why = r.why;
        return r.outcome;
    }
    engine::ClaudeSignIn stored() {
        engine::ClaudeSignIn got;
        std::string bad;
        CHECK_MSG(engine::read_claude_sign_in(vault::SecretBytes(std::string_view(vault.get("emma", kName))), got, bad), bad);
        return got;
    }
    int grant() {
        const std::string t(stored().refresh_token.view_utf8());
        return std::atoi(t.c_str() + std::string("made-up-refresh-token-number-").size());
    }
};

void the_record_is_v1s() {
    CHECK(engine::verified_claude_secret_name("work") == kName);
    engine::ClaudeSignIn got;
    std::string why;
    const auto read = [&](const std::string& s) {
        return engine::read_claude_sign_in(vault::SecretBytes(std::string_view(s)), got, why);
    };
    CHECK(read(record_of(1, kStart)));
    CHECK(got.access_token.view_utf8() == access_of(1));
    CHECK(got.refresh_token.view_utf8() == refresh_of(1));
    CHECK(got.expires_at_ms == kStart + kLifeMs && got.obtained_at_ms && *got.obtained_at_ms == kStart);
    CHECK(got.email == "person@example.test" && got.phase == RenewalPhase::rest);
    const std::string head = "{\"version\":1,\"email\":\"a@b.test\",\"credential\":";
    const std::string grant = "{\"accessToken\":\"a\",\"refreshToken\":\"r\",\"expiresAt\":5.5,\"scopes\":[\"user:inference\"]}";
    CHECK(read(head + grant + "}"));  // v1 before obtainedAt was recorded
    CHECK(!got.obtained_at_ms);
    CHECK(read(head + grant + ",\"obtainedAt\":null}"));
    // An escape in a token is the character it stands for.
    CHECK(read(head + "{\"accessToken\":\"a\\u0062\\/\\\"\",\"refreshToken\":\"r\",\"expiresAt\":5,\"scopes\":[\"user:inference\"]}}"));
    CHECK(got.access_token.view_utf8() == "ab/\"");
    for (const std::string& bad : std::vector<std::string>{
             "", "[]", "{}", head + grant, head + grant + "} x", head + grant + ",\"version\":1}",
             "{\"version\":2,\"email\":\"a@b.test\",\"credential\":" + grant + "}",
             "{\"version\":true,\"email\":\"a@b.test\",\"credential\":" + grant + "}",
             "{\"version\":1,\"email\":\"a b@c\",\"credential\":" + grant + "}",
             "{\"version\":1,\"credential\":" + grant + "}",
             head + grant + ",\"renewal\":\"later\"}",
             head + "{\"accessToken\":\"a a\",\"refreshToken\":\"r\",\"expiresAt\":5,\"scopes\":[\"user:inference\"]}}",
             head + "{\"accessToken\":\"\",\"refreshToken\":\"r\",\"expiresAt\":5,\"scopes\":[\"user:inference\"]}}",
             head + "{\"accessToken\":\"a\",\"refreshToken\":\"r\\n\",\"expiresAt\":5,\"scopes\":[\"user:inference\"]}}",
             head + "{\"accessToken\":\"a\",\"refreshToken\":\"r\",\"expiresAt\":true,\"scopes\":[\"user:inference\"]}}",
             head + "{\"accessToken\":\"a\",\"refreshToken\":\"r\",\"expiresAt\":0,\"scopes\":[\"user:inference\"]}}",
             head + "{\"accessToken\":\"a\",\"refreshToken\":\"r\",\"expiresAt\":1e999,\"scopes\":[\"user:inference\"]}}",
             head + "{\"accessToken\":\"a\",\"refreshToken\":\"r\",\"expiresAt\":5,\"scopes\":[\"user:profile\"]}}",
             head + "{\"accessToken\":\"a\",\"refreshToken\":\"r\",\"expiresAt\":5,\"scopes\":\"user:inference\"}}",
             head + std::string(70000, '[') + "}"}) {
        CHECK_MSG(!read(bad), bad.substr(0, 200));
        CHECK(got.record.empty() && got.access_token.empty() && got.refresh_token.empty());
    }
}

void renews_at_half_life_and_stores_before_use() {
    Rig g;
    CHECK(g.outcome() == R::not_due);
    g.now = kStart + 4 * kHour - 1;
    CHECK(g.outcome() == R::not_due);
    CHECK(g.wire.backend.connects == 0);
    g.now = kStart + 4 * kHour;
    auto r = g.run();
    CHECK(r.outcome == R::renewed);
    CHECK((g.steps == std::vector<std::string>{"lock", "journal", "reply", "save"}));
    CHECK(r.access_token.view_utf8() == access_of(2) && r.refresh_token.view_utf8() == refresh_of(2));
    const auto now = g.stored();
    CHECK(g.grant() == 2 && now.phase == RenewalPhase::rest);
    CHECK(now.expires_at_ms == g.now + kLifeMs && *now.obtained_at_ms == g.now);
    // The CLI's own request, to its own endpoint, and the grant's other fields kept.
    CHECK(g.wire.provider.last_body ==
          "{\"grant_type\":\"refresh_token\",\"refresh_token\":\"" + refresh_of(1) +
              "\",\"client_id\":\"00000000-1111-2222-3333-444444444444\",\"scope\":\"user:inference user:profile\"}");
    CHECK(g.wire.backend.last_dial.host == "platform.claude.com" && g.wire.backend.last_dial.port == 443);
    CHECK(g.wire.backend.last_dial.budget_ms == engine::HttpsTokenEndpoint::kConnectMs);
    CHECK(now.record.view_utf8().find("\"subscriptionType\":\"max\"") != std::string_view::npos);
    CHECK(g.outcome() == R::not_due);
}

void busy_waits_for_the_end_and_forced_does_not_end_work() {
    Rig g;
    g.now = kStart + 5 * kHour;
    CHECK(g.outcome(true) == R::not_due);
    CHECK(g.outcome(true, true) == R::not_due);
    g.now = kStart + kLifeMs - 60000;
    CHECK(g.outcome(true) == R::renewed);
    CHECK(g.outcome(false, true) == R::renewed);  // fresh, but a driver's token was refused
    CHECK(g.grant() == 3);
}

void a_lost_answer_is_sent_once_more_and_never_a_third_time() {
    Rig g;
    g.now = kStart + 5 * kHour;
    g.wire.provider.mood = Mood::lost;
    CHECK(g.outcome() == R::deferred);
    CHECK(g.stored().phase == RenewalPhase::sending && g.grant() == 1);
    g.wire.provider.mood = Mood::grant;
    CHECK(g.outcome() == R::interrupted);  // spent the first time: the provider ends the login
    CHECK(g.stored().phase == RenewalPhase::resending);
    CHECK(g.wire.provider.requests == 2);
    for (int i = 0; i < 3; ++i) CHECK(g.outcome(false, true) == R::interrupted);
    CHECK(g.wire.provider.requests == 2);
    // A sign-in starts again.
    g.wire.provider.live = {7};
    g.wire.provider.minted = 7;
    std::string why;
    CHECK(engine::store_claude_sign_in(g.vault.where(), vault::SecretBytes(std::string_view(record_of(7, g.now))), {}, why));
    CHECK(g.stored().phase == RenewalPhase::rest && g.grant() == 7);
    CHECK(g.outcome(false, true) == R::renewed);
}

// A sign-in finished as it is cancelled, or as the server stops, while a renewal holds the account's lock: it waits for that
// renewal and is kept. One that no renewal could hold so long is given up, in a bounded number of pauses.
void a_finished_sign_in_outwaits_a_renewal_though_stopped() {
    for (const bool ends : {true, false}) {
        Rig g;
        const vault::SecretBytes record(std::string_view(record_of(7, g.now)));
        std::filesystem::create_directories(std::filesystem::path(g.vault.lock_path()).parent_path());
        std::filesystem::permissions(std::filesystem::path(g.vault.lock_path()).parent_path(), std::filesystem::perms::owner_all);
        auto renewal = std::make_unique<vault::fs::SlotLock>();
        CHECK(vault::fs::SlotLock::acquire(g.vault.lock_path(), *renewal).ok());
        std::uint64_t waited = 0;
        const auto pause = engine::sign_in_save_pause([] { return true; }, [&] {
            if (++waited == 30 && ends) renewal.reset();
        });
        std::string why;
        CHECK(engine::store_claude_sign_in(g.vault.where(), record, pause, why) == ends);
        CHECK(waited == (ends ? 30 : engine::kRenewalWorstMs / 100));
        renewal.reset();
        CHECK(g.grant() == (ends ? 7 : 1));
    }
}

void a_request_that_never_landed_is_recovered_by_the_resend() {
    Rig g;
    g.now = kStart + 5 * kHour;
    g.wire.backend.script.write_io = outbound::Io::failed;  // the connection breaks as the request is written
    CHECK(g.outcome() == R::deferred);
    CHECK(g.stored().phase == RenewalPhase::sending);
    CHECK(g.wire.provider.requests == 0);
    g.wire.backend.script.write_io = outbound::Io::ok;
    CHECK(g.outcome() == R::renewed);
    CHECK(g.grant() == 2);
}

void a_resend_is_the_last_whatever_answers() {
    for (const Mood mood : {Mood::lost, Mood::busy, Mood::garbage}) {
        Rig g;
        g.now = kStart + 5 * kHour;
        g.wire.backend.script.write_io = outbound::Io::failed;
        CHECK(g.outcome() == R::deferred);
        g.wire.backend.script.write_io = outbound::Io::ok;
        g.wire.provider.mood = mood;
        CHECK(g.outcome() == R::interrupted);
        g.wire.provider.mood = Mood::grant;
        CHECK(g.outcome(false, true) == R::interrupted);
        CHECK(g.wire.provider.requests == 1);
    }
}

void never_left_and_refused_defer() {
    Rig g;
    g.now = kStart + 5 * kHour;
    const std::string before = g.vault.get("emma", kName);
    g.wire.backend.script.connect_ok = false;
    CHECK(g.outcome() == R::deferred);
    CHECK(g.vault.get("emma", kName) == before);
    // A classical key exchange, and a certificate of another name: refused before the journal and before any byte.
    g.wire.backend.script.connect_ok = true;
    g.wire.backend.script.tls.kex = "X25519";
    CHECK(g.outcome() == R::deferred);
    g.wire.backend.script.tls = fake::hybrid_tls();
    g.wire.backend.script.tls.verified_name = "elsewhere.test";
    CHECK(g.outcome() == R::deferred);
    g.wire.backend.script.tls = fake::hybrid_tls();
    g.cancel = true;
    CHECK(g.outcome() == R::deferred);
    g.cancel = false;
    CHECK(g.vault.get("emma", kName) == before);
    CHECK(g.wire.provider.requests == 0 && g.wire.backend.sent.str().empty());
    // Refused for now, any number of times: nothing was spent, and it is a first request each time.
    g.wire.provider.mood = Mood::busy;
    for (int i = 0; i < 4; ++i) CHECK(g.outcome() == R::deferred);
    CHECK(g.vault.get("emma", kName) == before);
    g.wire.provider.mood = Mood::grant;
    CHECK(g.outcome() == R::renewed);
}

void a_cancel_never_cuts_a_request_that_was_sent() {
    Rig g;
    g.now = kStart + 5 * kHour;
    g.at_step = [&](std::string_view s) {
        if (s == "journal") g.cancel = true;  // the server is stopping
    };
    CHECK(g.outcome() == R::renewed);
    CHECK(g.grant() == 2);
}

void invalid_grant_is_revoked_and_never_sent_again() {
    Rig g;
    g.now = kStart + 5 * kHour;
    g.wire.provider.live.clear();
    CHECK(g.outcome() == R::revoked);
    CHECK(g.stored().phase == RenewalPhase::revoked);
    CHECK(g.outcome(false, true) == R::revoked);
    CHECK(g.wire.provider.requests == 1);
    CHECK(engine::claude_access(g.stored(), g.now) == engine::ClaudeAccess::token);  // the access token has life left
    CHECK(engine::claude_access(g.stored(), kStart + kLifeMs) == engine::ClaudeAccess::sign_in);
}

// The server ends at each step, and the next one goes on: never a third send, never a login lost but in the one window.
void cut_at_every_step() {
    struct Case {
        const char* step;
        RenewalPhase left;
        int stored;
        R next;
    };
    for (const Case c : {Case{"lock", RenewalPhase::rest, 1, R::renewed}, Case{"journal", RenewalPhase::sending, 1, R::renewed},
                         Case{"reply", RenewalPhase::sending, 1, R::interrupted}, Case{"save", RenewalPhase::rest, 2, R::not_due}}) {
        Rig g;
        g.now = kStart + 5 * kHour;
        g.cut_at = c.step;
        bool cut = false;
        try {
            (void)g.run();
        } catch (const Rig::Cut&) {
            cut = true;
        }
        CHECK_MSG(cut, c.step);
        CHECK_MSG(!g.vault.locked(), c.step);
        CHECK_MSG(g.stored().phase == c.left && g.grant() == c.stored, c.step);
        g.cut_at.clear();
        CHECK_MSG(g.outcome() == c.next, c.step);
        CHECK_MSG(g.wire.provider.requests <= 2, c.step);
    }
}

void the_journal_is_on_the_disk_before_the_first_byte() {
    Rig g;
    g.now = kStart + 5 * kHour;
    bool looked = false;
    const auto old = g.wire.backend.script.on_op;
    g.wire.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "write" && !looked) {
            looked = true;
            CHECK(g.stored().phase == RenewalPhase::sending);  // another VaultStore, from the disk
            CHECK(g.vault.locked());
        }
        old(op);
    };
    CHECK(g.outcome() == R::renewed);
    CHECK(looked);
    CHECK(!g.vault.locked());
}

void a_disk_that_takes_no_write() {
    const auto fail = [](int from) {
        auto n = std::make_shared<int>(0);
        vault::fs::set_fault_hook_for_test([n, from](vault::fs::FsOp op, const std::string&) {
            return op == vault::fs::FsOp::write_temp && ++*n >= from
                       ? vault::Status::fail(vault::ErrorCode::io_error, "no space left (made up)")
                       : vault::Status::success();
        });
    };
    {
        Rig g;
        g.now = kStart + 5 * kHour;
        fail(1);
        CHECK(g.outcome() == R::deferred);  // no journal: nothing is sent
        vault::fs::set_fault_hook_for_test({});
        CHECK(g.wire.provider.requests == 0 && g.pauses > 0);
        CHECK(g.outcome() == R::renewed);
    }
    {
        Rig g;
        g.now = kStart + 5 * kHour;
        fail(2);
        CHECK(g.outcome() == R::deferred);  // the answer could not be kept
        vault::fs::set_fault_hook_for_test({});
        CHECK(g.why.find("no space left") != std::string::npos);
        CHECK(g.stored().phase == RenewalPhase::sending);
    }
    {
        // The disk is well again while the save is still being tried.
        Rig g;
        g.now = kStart + 5 * kHour;
        auto n = std::make_shared<int>(0);
        vault::fs::set_fault_hook_for_test([n](vault::fs::FsOp op, const std::string&) {
            if (op != vault::fs::FsOp::write_temp) return vault::Status::success();
            ++*n;
            return *n > 1 && *n < 6 ? vault::Status::fail(vault::ErrorCode::io_error, "no space left (made up)")
                                    : vault::Status::success();
        });
        CHECK(g.outcome() == R::renewed);
        vault::fs::set_fault_hook_for_test({});
        CHECK(g.grant() == 2 && g.pauses == 4);
    }
}

void one_renewal_at_a_time() {
    Rig g;
    g.now = kStart + 5 * kHour;
    Wire other;
    R second = R::renewed;
    g.at_step = [&](std::string_view s) {
        if (s != "journal") return;
        engine::VaultClaudeSignInStore store(g.vault.where(), {});
        engine::HttpsTokenEndpoint endpoint(other.backend, [] { return std::uint64_t{0}; });
        const std::atomic<bool> never{false};
        second = engine::renew_claude_sign_in(
            {store, endpoint, [] { return drivers::claude_renewal::read_claude_oauth_settings(kCli); }, {}},
            {false, true, g.now}, never).outcome;
        std::string why;
        int waits = 0;
        CHECK(!engine::store_claude_sign_in(g.vault.where(), vault::SecretBytes(std::string_view(record_of(9, g.now))),
                                            [&] { ++waits; }, why, 5));
        CHECK(waits == 4);
        // Another account is not held by this one's lock.
        engine::VaultClaudeSignInStore elsewhere(g.vault.where("other"), {});
        vault::SecretBytes none;
        CHECK(elsewhere.open(none, why) == engine::ClaudeSignInStore::Found::no);
    };
    CHECK(g.outcome() == R::renewed);
    CHECK(second == R::deferred && other.backend.connects == 0);
    CHECK(g.grant() == 2);
}

void what_an_answer_short_of_a_grant_leaves() {
    engine::ClaudeSignIn old;
    std::string why;
    CHECK(engine::read_claude_sign_in(vault::SecretBytes(std::string_view(record_of(1, kStart, ",\"renewal\":\"sending\""))), old, why));
    const auto made = [&](const std::string& answer, engine::ClaudeSignIn& out) {
        const auto rec = engine::claude_record_granted(old, vault::SecretBytes(std::string_view(answer)), kStart + 5);
        if (rec.empty()) return false;
        const bool ok = engine::read_claude_sign_in(rec, out, why);
        CHECK_MSG(ok && out.phase == RenewalPhase::rest, why);
        return ok;
    };
    engine::ClaudeSignIn got;
    // A new refresh token and no usable access token or life: kept, with ten minutes.
    for (const char* rest : {"", ",\"access_token\":\"new\"", ",\"access_token\":\"new\",\"expires_in\":true",
                             ",\"access_token\":\"new\",\"expires_in\":0", ",\"access_token\":7,\"expires_in\":60"}) {
        CHECK(made("{\"refresh_token\":\"next\"" + std::string(rest) + "}", got));
        CHECK(got.refresh_token.view_utf8() == "next");
        CHECK(got.expires_at_ms == kStart + 5 + engine::kShortLifeMs);
    }
    CHECK(got.access_token.view_utf8() == access_of(1));
    // No new refresh token: the old one goes on (as the Claude CLI takes it).
    CHECK(made("{\"access_token\":\"new\",\"expires_in\":60}", got));
    CHECK(got.refresh_token.view_utf8() == refresh_of(1) && got.expires_at_ms == kStart + 5 + 60000);
    CHECK(made("{\"access_token\":\"new\",\"expires_in\":60,\"refresh_token\":null}", got));
    // Scopes without inference keep the old ones; with it they are the answer's.
    CHECK(made("{\"access_token\":\"n\",\"expires_in\":60,\"scope\":\"user:profile\"}", got) && got.scopes.size() == 2);
    CHECK(made("{\"access_token\":\"n\",\"expires_in\":60,\"scope\":\" user:inference \"}", got) && got.scopes.size() == 1);
    CHECK(made("{\"access_token\":\"n\",\"expires_in\":1e300}", got) &&
          got.expires_at_ms == kStart + 5 + engine::kMaxLifeSeconds * 1000);
    // The last of a name given twice, as JSON readers take it.
    CHECK(made("{\"refresh_token\":\"x\",\"refresh_token\":\"y\"}", got) && got.refresh_token.view_utf8() == "y");
    for (const char* bad : {"", "[]", "{}", "{\"refresh_token\":\"\",\"access_token\":\"n\"}", "{\"refresh_token\":7}",
                            "{\"refresh_token\":\"a b\"}", "{\"access_token\":\"\"}", "{\"refresh_token\":\"x\""}) {
        CHECK_MSG(!made(bad, got), bad);
    }
}

// The provider keeps the refresh token it was sent: its answer names it, and the client's scrub must not eat it.
void a_refresh_token_that_comes_back_is_kept() {
    Rig g;
    g.now = kStart + 5 * kHour;
    const auto old = g.wire.backend.script.on_op;
    g.wire.backend.script.on_op = [&](const char* op) {
        old(op);
        if (std::string(op) == "read" && g.wire.provider.requests == 1) {
            g.wire.backend.script.response = fake::ok_response(
                "{\"access_token\":\"" + access_of(2) + "\",\"expires_in\":28800,\"refresh_token\":\"" + refresh_of(1) + "\"}");
        }
    };
    CHECK(g.outcome() == R::renewed);
    CHECK(g.grant() == 1 && g.stored().access_token.view_utf8() == access_of(2));
}

void what_cannot_be_renewed_sends_nothing() {
    Rig g;
    g.now = kStart + 5 * kHour;
    g.cli = "no settings here";
    CHECK(g.outcome() == R::no_settings);
    g.cli = kCli;
    CHECK(g.vault.put("emma", kName, "{\"version\":1}"));
    CHECK(g.outcome() == R::unusable);
    CHECK(g.why.find("version") == std::string::npos && !g.why.empty());
    engine::VaultClaudeSignInStore none(g.vault.where("another"), {});
    engine::HttpsTokenEndpoint endpoint(g.wire.backend, [] { return std::uint64_t{0}; });
    CHECK(engine::renew_claude_sign_in({none, endpoint, {}, {}}, {false, true, g.now}, g.cancel).outcome == R::none);
    CHECK(g.wire.backend.connects == 0);
}

// The server's seat before the AIs', and a record nobody gave this account is never found.
void where_a_sign_in_is_looked_for() {
    CHECK((engine::claude_sign_in_seats({"emma", "server", "emma", "otto"}) ==
           std::vector<std::string>{"server", "emma", "otto"}));
    Rig g;
    CHECK(g.vault.put("otto", "ACCT_OTHER_VERIFIED_CLAUDE_JSON", record_of(3, kStart)));
    engine::VaultClaudeSignInStore other(g.vault.where("other"), {});
    vault::SecretBytes got;
    std::string why;
    CHECK(other.open(got, why) == engine::ClaudeSignInStore::Found::no);
    // A first sign-in goes to the first seat; one that replaces another goes where that is.
    CHECK(engine::store_claude_sign_in(g.vault.where("new"), vault::SecretBytes(std::string_view(record_of(4, kStart))), {}, why));
    CHECK(!g.vault.get("server", "ACCT_NEW_VERIFIED_CLAUDE_JSON").empty());
    CHECK(engine::store_claude_sign_in(g.vault.where(), vault::SecretBytes(std::string_view(record_of(5, kStart))), {}, why));
    CHECK(g.vault.get("server", kName).empty() && g.grant() == 5);
    CHECK(!engine::store_claude_sign_in(g.vault.where(), vault::SecretBytes(std::string_view("{}")), {}, why));
    CHECK(g.grant() == 5);
}

void an_access_never_renews() {
    Rig g;
    auto in = g.stored();
    CHECK(engine::claude_access(in, kStart) == engine::ClaudeAccess::token);
    CHECK(engine::claude_access(in, kStart + kLifeMs - 60001) == engine::ClaudeAccess::token);
    CHECK(engine::claude_access(in, kStart + kLifeMs - 60000) == engine::ClaudeAccess::wait);
    in.phase = RenewalPhase::sending;
    CHECK(engine::claude_access(in, kStart + kLifeMs) == engine::ClaudeAccess::wait);
    in.phase = RenewalPhase::resending;
    CHECK(engine::claude_access(in, kStart + kLifeMs) == engine::ClaudeAccess::sign_in);
    CHECK(engine::claude_access(in, kStart) == engine::ClaudeAccess::token);
}

}  // namespace

int main() {
    the_record_is_v1s();
    renews_at_half_life_and_stores_before_use();
    busy_waits_for_the_end_and_forced_does_not_end_work();
    a_lost_answer_is_sent_once_more_and_never_a_third_time();
    a_finished_sign_in_outwaits_a_renewal_though_stopped();
    a_request_that_never_landed_is_recovered_by_the_resend();
    a_resend_is_the_last_whatever_answers();
    never_left_and_refused_defer();
    a_cancel_never_cuts_a_request_that_was_sent();
    invalid_grant_is_revoked_and_never_sent_again();
    cut_at_every_step();
    the_journal_is_on_the_disk_before_the_first_byte();
    a_disk_that_takes_no_write();
    one_renewal_at_a_time();
    what_an_answer_short_of_a_grant_leaves();
    a_refresh_token_that_comes_back_is_kept();
    what_cannot_be_renewed_sends_nothing();
    where_a_sign_in_is_looked_for();
    an_access_never_renews();
    return check::finish("claude_renewal_test");
}
