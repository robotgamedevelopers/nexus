#include "app/broker/ssh_job_sweep.h"

#include "app/broker/ssh_job.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace nexus::app::broker::ssh_job {

namespace {

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

std::vector<std::string_view> words_of(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        const std::size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '\r') ++i;
        if (i > start) out.push_back(line.substr(start, i - start));
    }
    return out;
}

void erase_id(std::vector<std::string>& ids, const std::string& id) {
    ids.erase(std::remove(ids.begin(), ids.end(), id), ids.end());
}

}  // namespace

const char* machine_says_name(MachineSays says) {
    switch (says) {
        case MachineSays::exited: return "exit";
        case MachineSays::running: return "running";
        case MachineSays::unknown: return "unknown";
        case MachineSays::unreached: return "unreached";
    }
    return "unreached";
}

const char* sweep_phase_name(SweepPhase phase) {
    switch (phase) {
        case SweepPhase::idle: return "idle";
        case SweepPhase::asking: return "asking";
        case SweepPhase::waiting: return "waiting";
    }
    return "idle";
}

MachineAnswer read_machine_answer(std::optional<int> /*code*/, std::string_view output) {
    // v1 _call (broker_tools.py:1966-1975) and job_state (:1689-1704): the script's own line, among the first eight,
    // whatever ssh's code; a refused job, and no such line, are the machine not reached.
    std::size_t at = 0;
    for (int line_no = 0; line_no < 8 && at <= output.size(); ++line_no) {
        const std::size_t nl = output.find('\n', at);
        const std::string_view line = output.substr(at, nl == std::string_view::npos ? std::string_view::npos : nl - at);
        if (starts_with(line, "nexus-job-exit ")) {
            MachineAnswer a{MachineSays::exited, {}};
            const std::vector<std::string_view> said = words_of(line);
            if (said.size() > 2) a.exit = utf8_replace(said[2].substr(0, 16));
            return a;
        }
        if (starts_with(line, "nexus-job-running ")) return {MachineSays::running, {}};
        if (starts_with(line, "nexus-job-unknown ")) return {MachineSays::unknown, {}};
        if (starts_with(line, "nexus-job-refused ")) return {MachineSays::unreached, {}};
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    return {MachineSays::unreached, {}};
}

bool done_with(MachineSays says) { return says == MachineSays::exited || says == MachineSays::unknown; }

// ---- JobSweeper ----

JobSweeper::JobSweeper(jobs::OwnedLedger& ledger, std::string owner, AskFn ask, SweepSettings settings)
    : ledger_(ledger), owner_(std::move(owner)), ask_(std::move(ask)), settings_(settings), wait_(settings.every) {}

std::vector<jobs::OwnedEntry> JobSweeper::held_ssh() const {
    std::vector<jobs::OwnedEntry> out;
    for (jobs::OwnedEntry& e : ledger_.list(owner_)) {
        if (!e.ssh_job.empty() && !e.ssh_host.empty()) out.push_back(std::move(e));
    }
    return out;
}

bool JobSweeper::on_ledger(const std::string& own_id) const {
    for (const jobs::OwnedEntry& e : ledger_.list(owner_)) {
        if (e.id == own_id && !e.ssh_job.empty()) return true;
    }
    return false;
}

bool JobSweeper::asking_live() const { return asking_.has_value() && on_ledger(asking_->own_id); }

std::vector<std::string> JobSweeper::todo() const {
    std::vector<std::string> out;
    for (std::size_t i = next_; i < todo_.size(); ++i) out.push_back(todo_[i].own_id);
    return out;
}

std::vector<std::string> JobSweeper::fresh() const {
    std::vector<std::string> out;
    for (const jobs::OwnedEntry& e : held_ssh()) {
        if (std::find(asked_.begin(), asked_.end(), e.id) == asked_.end()) out.push_back(e.id);
    }
    return out;
}

std::vector<std::string> JobSweeper::asked_order() const {
    const std::vector<jobs::OwnedEntry> held = held_ssh();
    std::vector<std::string> out;
    for (const std::string& id : asked_) {
        for (const jobs::OwnedEntry& e : held) {
            if (e.id == id) {
                out.push_back(id);
                break;
            }
        }
    }
    return out;
}

void JobSweeper::kick(std::int64_t now) {
    before_ = -1;
    wait_ = settings_.every;
    quiet_ = false;
    start(now);
}

bool JobSweeper::tick(std::int64_t now) {
    if (phase_ != SweepPhase::waiting || now < due_) return false;
    start(now);
    return true;
}

void JobSweeper::close() {
    phase_ = SweepPhase::idle;
    asking_.reset();
    todo_.clear();
    next_ = 0;
    unreached_.clear();
    before_ = -1;
    wait_ = settings_.every;
    quiet_ = false;
}

void JobSweeper::start(std::int64_t now) {
    asking_.reset();  // an ask under way is dropped: its answer, when it comes, names a ticket not current
    unreached_.clear();
    const std::vector<std::string> fresh_ids = fresh();
    std::vector<std::string> ordered = fresh_ids;
    for (std::string& id : asked_order()) ordered.push_back(std::move(id));
    asked_ = asked_order();  // forget the released
    std::vector<jobs::OwnedEntry> held = held_ssh();
    todo_.clear();
    next_ = 0;
    for (const std::string& id : ordered) {
        if (todo_.size() >= settings_.most) break;
        for (const jobs::OwnedEntry& e : held) {
            if (e.id == id) {
                todo_.push_back(Todo{e.id, e.ssh_host, e.ssh_job});
                break;
            }
        }
    }
    go(now);
}

void JobSweeper::take(const SweepAsk& ask, const MachineAnswer& said, bool live) {
    if (said.says == MachineSays::unreached) unreached_.insert(ask.host);
    if (!live) return;  // released meanwhile: its own id is gone, and nothing else is named by it
    const bool done = done_with(said.says) && !(faults_.unknown_held && said.says == MachineSays::unknown);
    if (done) {
        const jobs::Status s = ledger_.release(owner_, ask.own_id);
        if (s.ok() || s.code == jobs::Code::not_found) {
            erase_id(asked_, ask.own_id);
            return;
        }
    }
    // Held: asked now, so last in the ask order.
    erase_id(asked_, ask.own_id);
    asked_.push_back(ask.own_id);
}

void JobSweeper::go(std::int64_t now) {
    while (next_ < todo_.size()) {
        const Todo t = todo_[next_++];
        if (!on_ledger(t.own_id) || unreached_.count(t.host) > 0) continue;
        SweepAsk ask{++tickets_, t.own_id, t.host, t.job};
        phase_ = SweepPhase::asking;
        asking_ = ask;
        if (faults_.stale_acts) sent_faulty_.push_back(ask);
        if (ask_ && ask_(ask)) return;
        // It could not go: no answer from that machine, this sweep.
        asking_.reset();
        take(ask, MachineAnswer{MachineSays::unreached, {}}, true);
    }
    asking_.reset();
    todo_.clear();
    next_ = 0;
    const int n = static_cast<int>(held_ssh().size());
    if (n == 0) {
        phase_ = SweepPhase::idle;
        before_ = -1;
        wait_ = settings_.every;
        quiet_ = false;
        return;
    }
    const bool back = before_ != -1 && n >= before_;
    quiet_ = back;
    wait_ = (back && !faults_.no_backoff) ? std::min(wait_ * 2, settings_.longest) : settings_.every;
    before_ = n;
    phase_ = SweepPhase::waiting;
    due_ = now + wait_;
}

bool JobSweeper::answer(std::uint64_t ticket, const MachineAnswer& said, std::int64_t now) {
    if (!asking_.has_value() || asking_->ticket != ticket) {
        if (faults_.stale_acts) {
            for (const SweepAsk& old : sent_faulty_) {
                if (old.ticket == ticket) {
                    if (on_ledger(old.own_id)) take(old, said, true);
                    break;
                }
            }
        }
        return false;
    }
    const SweepAsk ask = *asking_;
    asking_.reset();
    take(ask, said, on_ledger(ask.own_id));
    go(now);
    return true;
}

// ---- The asks through the async job coordinator ----

std::shared_ptr<MachineRunner> walled_machine_runner() { return nullptr; }

std::string encode_machine_reply(const MachineReply& reply) {
    return (reply.code.has_value() ? std::to_string(*reply.code) : std::string("-")) + "\n" + reply.output;
}

MachineAnswer decode_machine_reply(std::string_view payload) {
    const std::size_t nl = payload.find('\n');
    if (nl == std::string_view::npos) return {MachineSays::unreached, {}};
    const std::string_view head = payload.substr(0, nl);
    std::optional<int> code;
    if (head != "-") {
        int c = 0;
        const auto r = std::from_chars(head.data(), head.data() + head.size(), c);
        if (r.ec != std::errc{} || r.ptr != head.data() + head.size()) return {MachineSays::unreached, {}};
        code = c;
    }
    return read_machine_answer(code, payload.substr(nl + 1));
}

SweepAsker::SweepAsker(engine::AsyncJobCoordinator& coordinator, engine::AsyncConnectionTag conn, std::string ai,
                       std::shared_ptr<MachineRunner> runner, std::function<std::uint64_t()> now_ms)
    : coordinator_(coordinator),
      conn_(conn),
      ai_(std::move(ai)),
      runner_(std::move(runner)),
      target_(std::make_shared<Target>()) {
    target_->now_ms = std::move(now_ms);
}

SweepAsker::~SweepAsker() { target_->sweeper = nullptr; }

void SweepAsker::bind(JobSweeper* sweeper) { target_->sweeper = sweeper; }

JobSweeper::AskFn SweepAsker::fn() {
    return [this](const SweepAsk& ask) { return (*this)(ask); };
}

bool SweepAsker::operator()(const SweepAsk& ask) {
    if (!runner_ || !target_->now_ms) return false;
    const std::uint64_t now_ms = target_->now_ms();
    const std::uint64_t slack_ms = static_cast<std::uint64_t>(kSlackSeconds) * 1000u;
    engine::AsyncJobSpec spec;
    spec.ai_name = ai_;
    spec.conn = conn_;
    spec.tool_name = "nexus_ssh job sweep";
    spec.started_at_ms = now_ms;
    spec.deadline_ms = now_ms <= UINT64_MAX - slack_ms ? now_ms + slack_ms : UINT64_MAX;
    spec.work = [runner = runner_, ai = ai_, host = ask.host,
                 remote = job_command("wait", ask.job, 0)](const std::atomic<bool>& cancel) {
        return encode_machine_reply(runner->run(ai, host, remote, kSlackSeconds, cancel));
    };
    std::weak_ptr<Target> weak = target_;
    const std::uint64_t ticket = ask.ticket;
    spec.on_reply = [weak, ticket](std::string payload) {
        const std::shared_ptr<Target> t = weak.lock();
        if (!t || t->sweeper == nullptr) return;
        const auto now_s = static_cast<std::int64_t>(t->now_ms() / 1000u);
        t->sweeper->answer(ticket, decode_machine_reply(payload), now_s);
    };
    // Ended other than by its work: no answer from the machine.
    spec.make_timeout_reply = [] { return std::string("timed out"); };
    spec.make_cancel_reply = [] { return std::string("cancelled"); };
    spec.make_stop_reply = [] { return std::string("stopped"); };
    spec.make_error_reply = [](const std::string&) { return std::string("failed"); };
    return coordinator_.submit(std::move(spec)).ok();
}

}  // namespace nexus::app::broker::ssh_job
