// The engine's wiring of the vendor CLI updater (vendor_updates.h).

#include "app/engine/vendor_updates.h"

#include "app/drivers/sessions.h"
#include "app/drivers/vendor_fetch.h"
#include "app/starlark/json_lite.h"
#include "app/starlark/starlark.h"
#include "app/store/store.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <utility>

namespace nexus::app::engine {

namespace vu = drivers::vendor_update;
namespace jl = nexus::starlark::detail;

namespace {

constexpr const char* kBookKind = "vendor_update_book";
constexpr const char* kBookKey = "book";
// The person's asks for a check of every harness (/update): the last one's number, and each harness's last answered.
constexpr const char* kAskedKind = "vendor_update_asked";
constexpr const char* kAsked = "*";
constexpr const char* kWords = "scripts/policy/vendor_updates.star";
// A program's answer is waited for this much longer than the program may run (the runner's own deadline ends it).
constexpr int kAnswerGraceSeconds = 60;
// A vendor's release answer (a GitHub release lists every asset) or a downloaded program: v1.0.80's bound.
constexpr std::size_t kOutputBytes = std::size_t{1} << 30;

std::string note_json(const vu::Note& n) {
    jl::JsonObject o;
    o["kind"] = jl::JsonValue(n.kind);
    for (const auto& [k, v] : n.fields) o[k] = jl::JsonValue(v);
    return jl::json_dump(jl::JsonValue(std::move(o)));
}

vu::Run run_of(const WalledRunResult& r) {
    vu::Run out;
    out.out = r.stdout_text;
    out.err = r.stderr_text.empty() ? r.error : r.stderr_text;
    if (!r.launched) out.end = vu::Run::End::NotStarted;
    else if (r.timed_out) out.end = vu::Run::End::TimedOut;
    else if (r.signaled) out.end = vu::Run::End::Signaled;
    else out.end = vu::Run::End::Exited;
    out.code = r.exit_code;
    return out;
}

} // namespace

VendorUpdates::VendorUpdates(Config cfg) : cfg_(std::move(cfg)) {
    vu::Service::Hooks h;
    h.submit = [this](const std::string& harness, std::function<void()> work, std::function<void()> done,
                      vu::Note* why) {
        if (!cfg_.jobs) {
            if (why != nullptr) why->kind = "no-jobs";
            return false;
        }
        AsyncJobSpec spec;
        spec.ai_name = "server";
        spec.conn = cfg_.conn;
        spec.tool_name = "vendor_update." + harness;
        spec.started_at_ms = cfg_.now_ms ? cfg_.now_ms() : 0;
        spec.deadline_ms = 0;   // a step is never cut part way: each program it runs has its own bound
        spec.work = [work](const std::atomic<bool>&) {
            work();
            return std::string("done");
        };
        spec.on_reply = [done](std::string) { done(); };
        const auto ended = [] { return std::string("ended"); };
        spec.make_timeout_reply = ended;
        spec.make_cancel_reply = ended;
        spec.make_stop_reply = ended;
        spec.make_error_reply = [](const std::string&) { return std::string("ended"); };
        const auto st = cfg_.jobs->submit(std::move(spec));
        if (!st.ok()) {
            if (why != nullptr) {
                why->kind = "job-refused";
                why->fields["detail"] = st.what;
            }
            return false;
        }
        return true;
    };
    h.ports = [this](const std::string& harness, const std::string& program, const std::vector<std::string>& ais) {
        vu::Ports p = cfg_.file_ports ? cfg_.file_ports() : vu::Ports{};
        const std::string seat = ais.empty() ? std::string() : ais.front();
        p.run = [this, seat](const std::vector<std::string>& argv, int seconds) { return run_as(seat, argv, seconds); };
        // The canary: each AI's own start of the program as it is installed, in its own wall.
        p.canary = [this, program, ais](const std::string&, std::vector<vu::Ready>* out, vu::Note* why) {
            (void)why;
            for (const std::string& ai : ais) {
                const vu::Run r = run_as(ai, {program, "--version"}, vu::kVersionSeconds);
                vu::Ready ready;
                ready.ai = ai;
                ready.ready = r.end == vu::Run::End::Exited && r.code == 0 && !vu::version_in(r.out).empty();
                if (!ready.ready) ready.reason = r.err.empty() ? r.out : r.err;
                out->push_back(std::move(ready));
            }
            return true;
        };
        // nexus's own copy (vendor_fetch.h): the release and the archive through the same walled curl.
        p.fetch = vu::fetch_port(vu::harness_binaries(cfg_.state_dir),
                                 [this, seat](const std::string& url, std::size_t limit, std::string* body, vu::Note* why) {
                                     const vu::Run r = run_as(seat, {"/usr/bin/curl", "-fsSL", "--max-time",
                                                                     std::to_string(vu::kFetchSeconds), url},
                                                              vu::kFetchSeconds);
                                     if (r.end != vu::Run::End::Exited || r.code != 0) {
                                         static const std::map<vu::Run::End, std::string> ends = {
                                             {vu::Run::End::Exited, "exited"},
                                             {vu::Run::End::Signaled, "signaled"},
                                             {vu::Run::End::NotFound, "not-found"},
                                             {vu::Run::End::NotStarted, "not-started"},
                                             {vu::Run::End::TimedOut, "timed-out"}};
                                         why->kind = "command";
                                         why->fields["command"] = "/usr/bin/curl -fsSL " + url;
                                         why->fields["end"] = ends.at(r.end);
                                         why->fields["code"] = std::to_string(r.code);
                                         why->fields["seconds"] = std::to_string(vu::kFetchSeconds);
                                         why->fields["said"] = r.err.substr(0, r.err.find('\n'));
                                         return false;
                                     }
                                     if (r.out.size() > limit) {
                                         why->kind = "fetch-too-large";
                                         why->fields["url"] = url;
                                         why->fields["limit"] = std::to_string(limit);
                                         return false;
                                     }
                                     *body = r.out;
                                     return true;
                                 });
        (void)harness;
        return p;
    };
    h.load = [this](std::string* text, bool* present, vu::Note* why) {
        if (cfg_.store == nullptr) {
            if (why != nullptr) why->kind = "no-store";
            return false;
        }
        const auto recs = cfg_.store->list(kBookKind, kBookKey);
        *present = false;
        for (const auto& r : recs) {
            if (r.key != kBookKey) continue;
            text->assign(reinterpret_cast<const char*>(r.value.data()), r.value.size());
            *present = true;
        }
        return true;
    };
    h.save = [this](const std::string& text, vu::Note* why) {
        if (cfg_.store == nullptr) {
            if (why != nullptr) why->kind = "no-store";
            return false;
        }
        const store::Bytes raw(text.begin(), text.end());
        const auto st = cfg_.store->transact(
            [&](store::Transaction& tx) { return tx.put(kBookKind, kBookKey, raw, store::SchemaVersion{1, 0, 0}); });
        if (!st.is_ok()) {
            if (why != nullptr) {
                why->kind = "store-refused";
                why->fields["detail"] = st.message();
            }
            return false;
        }
        return true;
    };
    h.log = [this](const std::string& harness, const vu::Note& n) { log(harness, n); };
    service_ = std::make_unique<vu::Service>(std::move(h), cfg_.state_dir + "/harness-keep", cfg_.state_dir);
}

VendorUpdates::~VendorUpdates() { close(); }

void VendorUpdates::open() {
    vu::Note why;
    if (!service_->open(&why)) log("", why);
    if (cfg_.store != nullptr) {
        for (const auto& r : cfg_.store->list(kAskedKind)) {
            const std::string text(reinterpret_cast<const char*>(r.value.data()), r.value.size());
            if (r.key == kAsked) generation_ = text;
            else done_[r.key] = text;
        }
    }
    if (cfg_.drivers != nullptr) {
        vu::Service* svc = service_.get();
        cfg_.drivers->set_program_gate([this, svc](drivers::Harness h, const std::string& binary, std::string* program,
                                             std::string* held) {
            const vu::StartGate g = svc->start(std::string(drivers::harness_name(h)), binary);
            started_[std::string(drivers::harness_name(h))] = generation_;
            if (!g.held.empty()) {
                *held = g.held.kind;
                return false;
            }
            *program = g.program;
            return true;
        });
    }
}

void VendorUpdates::close() {
    std::deque<Waiting> left;
    std::map<std::uint64_t, std::shared_ptr<std::promise<WalledRunResult>>> out;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return;
        closed_ = true;
        left.swap(waiting_);
        out.swap(out_);
    }
    WalledRunResult ended;
    ended.error = "the server is closing";
    for (auto& w : left) w.answer->set_value(ended);
    for (auto& [_, a] : out) a->set_value(ended);
    if (cfg_.drivers != nullptr) cfg_.drivers->set_program_gate(nullptr);
}

vu::Run VendorUpdates::run_as(const std::string& ai, const std::vector<std::string>& argv, int seconds) {
    auto answer = std::make_shared<std::promise<WalledRunResult>>();
    auto got = answer->get_future();
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_ || ai.empty()) {
            vu::Run r;
            r.end = vu::Run::End::NotStarted;
            r.err = closed_ ? "the server is closing" : "no AI on the harness to run it as";
            return r;
        }
        Waiting w;
        w.req.caller_ai = ai;
        w.req.conn = cfg_.conn;
        w.req.tool_name = "vendor_update";
        w.req.mode = WalledRunMode::SeatWorkspace;
        w.req.argv = argv;
        w.req.inherit_session_net_tcp = true;   // its updater and the check reach the vendor (443)
        w.req.timeout_ms = static_cast<std::uint64_t>(seconds) * 1000ULL;
        OutputCapSpec cap;
        cap.head_bytes = kOutputBytes;
        cap.tail_bytes = 0;
        w.req.output_cap_override = cap;
        w.req.command_hint = argv.empty() ? std::string() : argv.front();
        w.answer = answer;
        waiting_.push_back(std::move(w));
    }
    if (got.wait_for(std::chrono::seconds(seconds + kAnswerGraceSeconds)) != std::future_status::ready) {
        vu::Run r;
        r.end = vu::Run::End::TimedOut;
        r.err = "no answer from the walled runner";
        return r;
    }
    return run_of(got.get());
}

void VendorUpdates::tick() {
    std::deque<Waiting> now;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return;
        now.swap(waiting_);
    }
    for (auto& w : now) {
        if (cfg_.runner == nullptr) {
            WalledRunResult r;
            r.error = "the walled runner is not open";
            w.answer->set_value(r);
            continue;
        }
        std::uint64_t id = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            id = ++next_;
            out_[id] = w.answer;
        }
        const auto st = cfg_.runner->submit(std::move(w.req), [this, id](WalledRunResult r) {
            std::shared_ptr<std::promise<WalledRunResult>> a;
            {
                std::lock_guard<std::mutex> lk(mu_);
                const auto it = out_.find(id);
                if (it == out_.end()) return;   // closed meanwhile: already answered
                a = it->second;
                out_.erase(it);
            }
            a->set_value(std::move(r));
        });
        if (!st.ok()) {
            std::shared_ptr<std::promise<WalledRunResult>> a;
            {
                std::lock_guard<std::mutex> lk(mu_);
                const auto it = out_.find(id);
                if (it != out_.end()) {
                    a = it->second;
                    out_.erase(it);
                }
            }
            if (a) {
                WalledRunResult r;
                r.error = st.what;
                a->set_value(std::move(r));
            }
        }
    }
    if (cfg_.drivers == nullptr) return;
    std::map<std::string, vu::InUse> by;
    for (const std::string& sid : cfg_.drivers->session_ids()) {
        const auto* s = cfg_.drivers->session(sid);
        if (s == nullptr || s->config.binary.empty()) continue;
        const std::string h(drivers::harness_name(s->config.harness));
        vu::InUse& u = by[h];
        if (u.harness.empty()) {
            u.harness = h;
            u.program = s->config.binary;
            u.quiet = cfg_.drivers->all_turns_quiet(s->config.harness);
        }
        if (s->config.binary == u.program && std::find(u.ais.begin(), u.ais.end(), s->config.ai_name) == u.ais.end())
            u.ais.push_back(s->config.ai_name);
    }
    std::vector<vu::InUse> in_use;
    for (auto& [_, u] : by) {
        std::sort(u.ais.begin(), u.ais.end());
        in_use.push_back(std::move(u));
    }
    std::set<std::string> requested;
    for (const auto& [harness, generation] : started_) {
        const auto done = done_.find(harness);
        if (!generation.empty() && (done == done_.end() || done->second != generation)) requested.insert(harness);
    }
    const std::uint64_t at = cfg_.now_ms ? cfg_.now_ms() : 0;
    service_->tick(at, in_use, policy(), requested);
    for (const std::string& harness : service_->take_checked()) {
        // A check that ran answers what was asked before it began, or while it ran: the vendor was asked just now.
        const auto asked = started_.find(harness);
        if (asked == started_.end() || asked->second.empty() || done_[harness] == asked->second) continue;
        if (keep(harness, asked->second).is_ok()) done_[harness] = asked->second;
    }
    (void)cfg_.drivers->programs_answered(at);
}

store::Status VendorUpdates::keep(const std::string& key, const std::string& value) {
    if (cfg_.store == nullptr) return store::Status::failed("the server has no store");
    const store::Bytes raw(value.begin(), value.end());
    return cfg_.store->transact(
        [&](store::Transaction& tx) { return tx.put(kAskedKind, key, raw, store::SchemaVersion{1, 0, 0}); });
}

store::Status VendorUpdates::ask_all() {
    // Each ask is a new one: a number one past the last, kept before anything is told it is due.
    std::uint64_t last = 0;
    for (const char c : generation_) last = c >= '0' && c <= '9' && last < 1000000000000ULL ? last * 10 + static_cast<std::uint64_t>(c - '0') : 0;
    const std::string next = std::to_string(last + 1);
    if (const auto st = keep(kAsked, next); !st.is_ok()) return st;
    generation_ = next;
    return store::Status::ok();
}

vu::Policy VendorUpdates::policy() const {
    vu::Policy p;
    if (cfg_.starlark == nullptr) return p;
    const auto res = cfg_.starlark->call(kWords, "harness_updates", "[{}]");
    jl::JsonValue v;
    std::string err;
    if (!res.ok || !jl::parse_json(res.result_json, v, err)) return p;
    const auto* o = v.as_object();
    if (o == nullptr) return p;
    if (const auto it = o->find("every_seconds"); it != o->end()) {
        if (const auto* i = std::get_if<int64_t>(&it->second.data); i != nullptr && *i >= 0)
            p.every_ms = static_cast<std::uint64_t>(*i) * 1000ULL;
    }
    if (const auto it = o->find("pins"); it != o->end()) {
        if (const auto* pins = it->second.as_object()) {
            for (const auto& [h, ver] : *pins) {
                if (const auto* s = ver.as_string()) p.pins[h] = *s;
            }
        }
    }
    return p;
}

void VendorUpdates::log(const std::string& harness, const vu::Note& n) const {
    if (n.empty()) return;
    std::string line;
    if (cfg_.starlark != nullptr) {
        const std::string args = harness.empty()
                                     ? "[" + note_json(n) + "]"
                                     : "[" + jl::json_escape(harness) + "," + note_json(n) + "]";
        const auto res = cfg_.starlark->call(kWords, harness.empty() ? "vendor_update_text" : "vendor_update_line",
                                             args);
        jl::JsonValue v;
        std::string err;
        if (res.ok && jl::parse_json(res.result_json, v, err)) {
            if (const auto* s = v.as_string()) line = *s;
        }
    }
    if (line.empty()) line = "vendor update " + harness + ": " + n.kind;   // the words are missing: the kind alone
    std::fprintf(stderr, "nexus engine: %s\n", line.c_str());
}

} // namespace nexus::app::engine
