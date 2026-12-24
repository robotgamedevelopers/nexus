#include "app/engine/ai_facts.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <utility>

namespace nexus::app::engine {
namespace {

using sync::AiReadiness;

// v1 hasSignIn (src/sync/signin.cpp:103, enrollsByHelper): the providers nexus itself can sign in.
bool has_sign_in(const std::string& provider) {
    return provider == "claude" || provider == "codex" || provider == "antigravity" || provider == "grok" ||
           provider == "muse" || provider == "mock";
}

// The newest turn the AI answered in, 0 for none: by the driver's own flag the open one, or the last one opened when it
// ended well; else the last its text is of, for a turn whose end cleared the flag between two polls.
std::uint64_t answered_turn(const drivers::SessionSnapshot& snap) {
    if (snap.turn_answered && snap.open_turn != 0) return snap.open_turn;
    if (snap.turn_answered && snap.next_turn > 1) return snap.next_turn - 1;
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    for (auto it = snap.transcript.rbegin(); it != snap.transcript.rend(); ++it) {
        if (it->kind == Kind::AiText) return it->turn;
    }
    return 0;
}

}  // namespace

AiFacts::AiFacts(store::Store& store, AiFactsConfig config, Submit submit)
    : store_(store), config_(std::move(config)), submit_(std::move(submit)) {
    std::vector<std::string> names;
    for (std::size_t i = 0; i < config_.registry.ais.size(); ++i) {
        const auto& ai = config_.registry.ais[i];
        names.push_back(ai.name);
        const std::string first = ai.accounts.empty() ? std::string() : ai.accounts.front();
        settings_.push_back(roster_ai_settings(config_.registry, i, ai.preferred.empty() ? first : ai.preferred));
    }
    book_.track(names);
}

std::size_t AiFacts::index_of(const std::string& ai) const {
    const auto& ais = config_.registry.ais;
    return static_cast<std::size_t>(
        std::find_if(ais.begin(), ais.end(), [&](const auto& x) { return x.name == ai; }) - ais.begin());
}

const migration::V1Account* AiFacts::account(const std::string& name) const {
    for (const auto& a : config_.registry.accounts) {
        if (a.name == name) return &a;
    }
    return nullptr;
}

bool AiFacts::out_of_credits(const std::string& name) const {
    return !name.empty() && std::any_of(sessions_.begin(), sessions_.end(), [&](const auto& s) {
        return s.second.credits_out && s.second.account == name;
    });
}

AiSubject AiFacts::subject(const std::string& name) const {
    AiSubject s;
    s.name = name;
    const std::size_t i = index_of(name);
    if (i == config_.registry.ais.size()) return s;
    const auto& ai = config_.registry.ais[i];

    // The account its sessions use: the newest on a signed-in account, else the newest; with none, the one a new
    // session starts on, or another linked one while that is signed out (v1 health::subjects).
    const SeenSession* newest = nullptr;
    const SeenSession* newest_in = nullptr;
    for (const auto& [sid, seen] : sessions_) {
        if (seen.ai != name || !seen.live) continue;
        newest = &seen;
        if (!refused(seen.account)) newest_in = &seen;
    }
    if (newest_in != nullptr) newest = newest_in;
    if (newest != nullptr) {
        s.account = newest->account;
        s.harness = newest->harness;
        s.binary = newest->binary;
        s.cwd = newest->cwd;
        s.reads = newest->reads;
        s.needs_program = !newest->mock;
    } else {
        s.account = !ai.preferred.empty() ? ai.preferred : ai.accounts.empty() ? std::string() : ai.accounts.front();
        if (refused(s.account)) {
            for (const std::string& linked : ai.accounts) {
                if (account(linked) != nullptr && !refused(linked)) {
                    s.account = linked;
                    break;
                }
            }
        }
        if (const auto* a = account(s.account)) s.harness = a->provider;
        const auto binary = config_.binaries.find(s.harness);
        if (binary != config_.binaries.end()) s.binary = binary->second;
        s.cwd = roster_home(settings_[i], config_.roster);
        if (s.cwd.empty()) s.cwd = config_.state_dir + "/work/" + name;
    }
    s.signed_in = !refused(s.account);
    s.credits_out = out_of_credits(s.account);
    s.unreachable = unreachable_.count(s.account) != 0;
    if (!ai.instances.empty()) {
        s.machine = ai.instances.front().machine;
        s.here = same_machine(s.machine, config_.roster.machine, config_.roster.host_name);
    }
    if (!config_.roster.login_home.empty()) {
        s.default_home = config_.roster.login_home + "/" + std::string(kDefaultHomeUnderHome) + "/" + name;
    }
    s.proven = proven_.count(name) != 0;
    return s;
}

std::vector<std::string> AiFacts::linked(const std::string& name) const {
    const std::size_t i = index_of(name);
    return i == config_.registry.ais.size() ? std::vector<std::string>{} : config_.registry.ais[i].accounts;
}

std::vector<std::string> AiFacts::usable_subscriptions(const std::string& name, const std::string& provider) const {
    std::vector<std::string> out;
    for (const std::string& linked_name : linked(name)) {
        const auto* a = account(linked_name);
        if (a != nullptr && a->billing == migration::V1Billing::Subscription && a->provider == provider &&
            !refused(a->name) && !out_of_credits(a->name)) {
            out.push_back(a->name);
        }
    }
    return out;
}

bool AiFacts::usable(const std::string& name, const std::string& wanted) const {
    const auto names = linked(name);
    return std::find(names.begin(), names.end(), wanted) != names.end() && !refused(wanted);
}

sync::AiInfoRecord AiFacts::record(const std::string& name) const {
    sync::AiInfoRecord rec;
    rec.ai = name;
    const std::size_t i = index_of(name);
    if (i == config_.registry.ais.size()) return rec;
    const auto& ai = config_.registry.ais[i];
    rec.order = static_cast<std::uint32_t>(i);
    // v1 counts the subscriptions its harness can use (canRoute). v2 runs an AI on the provider of its default
    // account, so those are the ones of that provider, once it has a program.
    const auto* home = account(!ai.preferred.empty() ? ai.preferred
                               : ai.accounts.empty() ? std::string()
                                                     : ai.accounts.front());
    const std::string route = home != nullptr && config_.binaries.count(home->provider) != 0 ? home->provider : "";
    std::size_t subscriptions = 0;
    for (const std::string& linked : ai.accounts) {
        const auto* a = account(linked);
        if (a == nullptr) continue;
        rec.accounts.push_back({a->name, a->label, a->email, a->provider, has_sign_in(a->provider) && refused(a->name)});
        if (a->billing == migration::V1Billing::Subscription && a->provider == route) ++subscriptions;
    }
    rec.can_auto_account = subscriptions > 1;
    if (const auto* e = book_.find(name)) {
        rec.readiness = e->shown;
        if (e->shown == AiReadiness::NotReady || e->shown == AiReadiness::Unknown) rec.cause = e->verdict.cause;
    }
    return rec;
}

store::Status AiFacts::open() {
    dirty_ = true;
    return publish();
}

void AiFacts::session_seen(const drivers::SessionSnapshot& snap, std::uint64_t sid, bool live) {
    SeenSession seen;
    seen.ai = snap.config.ai_name;
    seen.account = snap.config.account;
    seen.harness = std::string(drivers::harness_name(snap.config.harness));
    seen.binary = snap.config.binary;
    seen.cwd = snap.config.project_dir;
    seen.reads = snap.config.read_dirs;
    seen.mock = snap.config.harness == drivers::Harness::Mock;
    seen.live = live;
    seen.held = snap.sign_in_held;
    seen.credits_out = snap.credits.out();
    seen.unreachable = snap.last_turn_errored && snap.last_error_code == "unreachable";
    const std::uint64_t opened = snap.next_turn == 0 ? 0 : snap.next_turn - 1;
    const auto [it, made] = sessions_.try_emplace(sid);
    if (made) {
        // What it came with is of a former run: a stored hold or answer is no news of the account. A turn still open
        // and unanswered (a driver handed over in the middle of one) can still answer in this run.
        seen.answered = snap.open_turn != 0 && !snap.turn_answered ? snap.open_turn - 1 : opened;
        it->second = std::move(seen);
        dirty_ = true;
        return;
    }
    const std::uint64_t answer = snap.last_turn_errored || snap.sign_in_held ? 0 : answered_turn(snap);
    const bool answers = answer > it->second.answered;
    // Text of a turn that then failed is no answer, also once the next turn has cleared the error.
    seen.answered = std::max(it->second.answered, snap.last_turn_errored || snap.sign_in_held ? opened : answer);
    if (it->second == seen) return;
    const SeenSession was = std::exchange(it->second, seen);
    if (answers) {
        refused_.erase(seen.account);
        unreachable_.erase(seen.account);
        answers_.insert(sid);
    }
    // The account's facts move when the session's do, never while they only stand (another session may know better).
    if (seen.held && !was.held) refused_.insert(seen.account);
    if (seen.unreachable && !was.unreachable) unreachable_.insert(seen.account);
    dirty_ = true;
}

void AiFacts::signed_in(const std::string& name) {
    if (refused_.erase(name) != 0) dirty_ = true;
}

void AiFacts::prompted(const std::string& ai) { (void)book_.prompted(ai); }

void AiFacts::look_again() {
    for (const auto& ai : config_.registry.ais) {
        const AiSubject s = subject(ai.name);
        const std::string print = ai_subject_fingerprint(s);
        const auto [it, made] = looked_.try_emplace(ai.name, print);
        const bool was_proven = s.proven;
        const bool moved = !made && it->second != print;
        if (moved) {
            it->second = print;
            proven_.erase(ai.name);
        }
        for (const std::uint64_t sid : answers_) {
            const SeenSession& x = sessions_.at(sid);
            if (x.live && x.ai == ai.name && x.account == s.account && x.binary == s.binary && x.cwd == s.cwd) {
                proven_.insert(ai.name);
            }
        }
        // The first look is no change: the book already wants its first check.
        if (moved || was_proven != (proven_.count(ai.name) != 0)) book_.changed(ai.name);
    }
    answers_.clear();
}

void AiFacts::take(const sync::AiCheckTicket& ticket, const sync::AiVerdict& verdict, std::uint64_t now_ms) {
    if (!book_.finish(ticket, verdict, now_ms)) return;
    dirty_ = true;
    const auto* e = book_.find(ticket.ai);
    if (e == nullptr || e->shown != AiReadiness::NotReady) return;
    const sync::AiReadyCause& c = e->verdict.cause;
    std::fprintf(stderr, "nexus engine: %s is not ready: check=%s harness=%s account=%s path=%s error=%s\n",
                 ticket.ai.c_str(), c.check.c_str(), c.harness.c_str(), c.account.c_str(), c.path.c_str(),
                 c.error.c_str());
}

void AiFacts::start(const sync::AiCheckTicket& ticket, std::uint64_t now_ms) {
    AiSubject s = subject(ticket.ai);
    if (config_.look != nullptr) {
        take(ticket, check_ai(s, *config_.look), now_ms);
        return;
    }
    auto found = std::make_shared<sync::AiVerdict>();
    AsyncJobSpec spec;
    // The server's own job, never an AI's (no AI's name holds a '#'): a stopped AI is still checked.
    spec.ai_name = "#readiness";
    spec.tool_name = "ai-check";
    spec.work = [s = std::move(s), found](const std::atomic<bool>&) {
        *found = check_ai(s, real_ai_files());
        return std::string("ok");
    };
    // A check that failed itself claims nothing: Unknown, until the next one.
    spec.make_error_reply = [](const std::string&) { return std::string("failed"); };
    spec.make_timeout_reply = [] { return std::string("failed"); };
    spec.make_stop_reply = [] { return std::string("failed"); };
    spec.make_cancel_reply = [] { return std::string("failed"); };
    spec.on_reply = [this, ticket, found](std::string outcome) {
        take(ticket, outcome == "ok" ? *found : sync::AiVerdict{}, now_ms_);
    };
    if (!submit_ || !submit_(std::move(spec))) take(ticket, sync::AiVerdict{}, now_ms);
}

store::Status AiFacts::tick(std::uint64_t now_ms) {
    now_ms_ = now_ms;
    if (dirty_) look_again();
    if (!book_.tick(now_ms).empty()) dirty_ = true;
    const auto due = book_.due(config_.registry.ais.size());
    if (!due.empty()) dirty_ = true;
    for (const sync::AiCheckTicket& ticket : due) start(ticket, now_ms);
    if (!dirty_) return store::Status::ok();
    return publish();
}

bool AiFacts::not_ready(const std::string& ai) const {
    const auto* e = book_.find(ai);
    return e != nullptr && e->shown == AiReadiness::NotReady;
}

store::Status AiFacts::publish() {
    std::map<std::string, store::Bytes> want;
    for (const auto& ai : config_.registry.ais) want.emplace(ai.name, sync::encode_ai_info_record(record(ai.name)));
    std::set<std::string> gone;
    for (const store::Record& held : store_.list(sync::kKindAiInfo)) {
        const auto it = want.find(held.key);
        if (it == want.end()) gone.insert(held.key);
        else if (it->second == held.value) want.erase(it);
    }
    if (!want.empty() || !gone.empty()) {
        const auto put = store_.transact([&](store::Transaction& tx) {
            for (const auto& [key, value] : want) {
                if (const auto st = tx.put(sync::kKindAiInfo, key, value); !st.is_ok()) return st;
            }
            for (const std::string& key : gone) {
                if (const auto st = tx.erase(sync::kKindAiInfo, key); !st.is_ok()) return st;
            }
            return store::Status::ok();
        });
        if (!put.is_ok()) return put;   // still dirty: written on a later tick
    }
    dirty_ = false;
    return store::Status::ok();
}

}  // namespace nexus::app::engine
