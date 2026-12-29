#include "grok_batch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::drivers::grok_batch {

namespace {

std::string strip(std::string_view s) {
    const char* ws = " \t\r\n\f\v";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(ws);
    return std::string(s.substr(b, e - b + 1));
}

// The first n code points of UTF-8 text (v1 cut by Python characters, not bytes).
std::string first_chars(std::string_view s, std::size_t n, bool& cut) {
    std::size_t chars = 0, i = 0;
    while (i < s.size()) {
        if (chars == n) {
            cut = true;
            return std::string(s.substr(0, i));
        }
        const unsigned char c = static_cast<unsigned char>(s[i]);
        i += c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
        ++chars;
    }
    cut = false;
    return std::string(s);
}

// A string the way Python's repr() writes it (v1's label={label!r}).
std::string py_repr(std::string_view s) {
    const bool dq = s.find('\'') != std::string_view::npos && s.find('"') == std::string_view::npos;
    const char q = dq ? '"' : '\'';
    std::string out(1, q);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == q) { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    out += q;
    return out;
}

std::string fmt1(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.1f", v);
    return buf;
}

const JsonValue* field(const JsonValue& o, std::string_view key) { return o.get(key); }

bool effort_word(std::string_view s) {
    return !s.empty() && s.size() <= 16 && std::all_of(s.begin(), s.end(), [](char c) { return c >= 'a' && c <= 'z'; });
}

std::string str_field(const JsonValue& o, std::string_view key) {
    const JsonValue* v = o.get(key);
    const std::string* s = v ? v->as_string() : nullptr;
    return s ? *s : std::string();
}

JsonValue opt_time(const std::optional<double>& t) { return t ? JsonValue(*t) : JsonValue(nullptr); }

std::string join(const std::vector<std::string>& lines) {
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i) out += '\n';
        out += lines[i];
    }
    return out;
}

} // namespace

EndHow turn_end(TurnOutcome outcome, bool abandoned) {
    if (outcome == TurnOutcome::Stopped) return {EndKind::Stop, std::string(kStoppedByUser)};
    if (abandoned) return {EndKind::Stop, std::string(kDriverStopped)};
    if (outcome == TurnOutcome::Ok) return {EndKind::Clear, std::string(kHostEnded)};
    return {EndKind::Clear, std::string(kTurnFailed)};
}

EndHow host_end(std::string_view why, bool person, bool abandoned) {
    if (abandoned) return {EndKind::Stop, std::string(kDriverStopped)};
    if (person) return {EndKind::Stop, std::string(kStoppedByUser)};
    return {EndKind::Clear, "its Grok host ended: " + std::string(why)};
}

std::string_view state_name(TaskState s) {
    switch (s) {
        case TaskState::Queued: return "queued";
        case TaskState::Working: return "working";
        case TaskState::Waiting: return "waiting";
        case TaskState::Finished: return "finished";
        case TaskState::Refused: return "refused";
        case TaskState::Cancelled: return "cancelled";
    }
    return "queued";
}

std::optional<TaskState> parse_state(std::string_view s) {
    for (TaskState t : {TaskState::Queued, TaskState::Working, TaskState::Waiting, TaskState::Finished,
                        TaskState::Refused, TaskState::Cancelled}) {
        if (state_name(t) == s) return t;
    }
    return std::nullopt;
}

Clock monotonic_clock() {
    return [] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    };
}

// ---------------------------------------------------------------------------------------------------------------
// GrokBatchState

GrokBatchState::GrokBatchState(unsigned max_subagents, Clock clock)
    : max_subagents_(std::max(1u, max_subagents)), clock_(std::move(clock)), limit_(max_subagents_) {}

void GrokBatchState::set_max_subagents(unsigned n) {
    max_subagents_ = std::max(1u, n);
    if (limit_ > max_subagents_) limit_ = max_subagents_;
}

unsigned GrokBatchState::effective_capacity() const {
    const unsigned available = max_subagents_ > native_running_ ? max_subagents_ - native_running_ : 0u;
    return std::min(limit_, available);
}

std::size_t GrokBatchState::active_count() const {
    std::size_t n = 0;
    for (const auto& id : order_) n += is_active(tasks_.at(id).state);
    return n;
}

std::vector<std::string> GrokBatchState::active_ids() const {
    std::vector<std::string> out;
    for (const auto& id : order_) {
        if (is_active(tasks_.at(id).state)) out.push_back(id);
    }
    return out;
}

std::vector<std::string> GrokBatchState::active_labels() const {
    std::vector<std::string> out;
    for (const auto& id : order_) {
        const BatchTask& t = tasks_.at(id);
        if (is_active(t.state)) out.push_back(t.label.empty() ? t.id : t.label);
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> GrokBatchState::active_runs() const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& id : order_) {
        const BatchTask& t = tasks_.at(id);
        if (is_active(t.state)) out.emplace_back(t.model, t.effort.empty() ? "medium" : t.effort);
    }
    return out;
}

Counts GrokBatchState::counts(std::string_view batch_id) const {
    Counts c;
    for (const auto& id : order_) {
        const BatchTask& t = tasks_.at(id);
        if (!batch_id.empty() && t.batch_id != batch_id) continue;
        switch (t.state) {
            case TaskState::Queued: ++c.queued; break;
            case TaskState::Working: ++c.working; break;
            case TaskState::Waiting: ++c.waiting; break;
            case TaskState::Finished: ++c.finished; break;
            case TaskState::Refused: ++c.refused; break;
            case TaskState::Cancelled: ++c.cancelled; break;
        }
    }
    return c;
}

const BatchTask* GrokBatchState::task(std::string_view id) const {
    auto it = tasks_.find(id);
    return it == tasks_.end() ? nullptr : &it->second;
}

BatchTask& GrokBatchState::add(BatchTask t) {
    const std::string id = t.id;
    auto [it, added] = tasks_.try_emplace(id, std::move(t));
    if (added) order_.push_back(id);
    return it->second;
}

Status GrokBatchState::submit(const JsonValue& raw_tasks, const JsonValue* limit, std::string_view default_model,
                              SubmitResult& out) {
    const JsonValue::Array* items = raw_tasks.as_array();
    if (!items || items->empty()) return Status::refused("submit requires a non-empty tasks list.");
    if (limit && !limit->is_null()) {
        const auto n = limit->is_int() ? limit->as_i64() : std::nullopt;
        if (!n || *n < 1) return Status::refused("limit must be a positive integer.");
        limit_ = static_cast<unsigned>(std::min<std::int64_t>(*n, max_subagents_));
    }

    stopped_ = false;  // A valid submission starts a new batch after /stop.
    ++batch_seq_;
    const std::string batch_id = "b" + std::to_string(batch_seq_);
    const double now = clock_();
    out = SubmitResult{};
    out.batch_id = batch_id;

    std::size_t idx = 0;
    for (const JsonValue& item : *items) {
        ++idx;
        const std::string pos_id = batch_id + "-t" + std::to_string(idx);
        auto refused = [&](std::string id, std::string label, std::string reason, std::string next) {
            const std::string base = id;
            for (std::size_t suffix = 1; tasks_.count(id); ++suffix) {
                id = base + "-" + std::to_string(suffix);
            }
            BatchTask t;
            t.id = std::move(id);
            t.batch_id = batch_id;
            t.label = std::move(label);
            t.state = TaskState::Refused;
            t.reason = std::move(reason);
            t.next_step = std::move(next);
            t.created_at = now;
            t.finished_at = now;
            return t;
        };
        if (!item.is_object()) {
            ++task_seq_;
            out.submitted.push_back(add(refused(pos_id, pos_id, "task entry is not an object",
                                                "pass an object with at least a non-empty prompt string")).id);
            continue;
        }
        const JsonValue* raw_id = item.get("id");
        if (raw_id && !raw_id->is_null() && (!raw_id->is_string() || strip(*raw_id->as_string()).empty())) {
            ++task_seq_;
            const std::string label = str_field(item, "label");
            out.submitted.push_back(add(refused(pos_id, label.empty() ? pos_id : label, "invalid task id",
                                                "omit id or pass a non-empty string id")).id);
            continue;
        }
        const std::string tid = (raw_id && raw_id->is_string()) ? strip(*raw_id->as_string()) : pos_id;
        bool cut = false;
        const std::string label_raw = strip(str_field(item, "label"));
        const std::string label = label_raw.empty() ? tid : first_chars(label_raw, 120, cut);
        std::string placement_raw = strip(str_field(item, "host"));
        if (placement_raw.empty()) placement_raw = strip(str_field(item, "placement"));
        const std::string placement = placement_raw.empty() ? "local" : first_chars(placement_raw, 64, cut);
        const std::string model_raw = strip(str_field(item, "model"));
        const std::string model = model_raw.empty() ? std::string(default_model) : first_chars(model_raw, 80, cut);

        if (auto it = tasks_.find(tid); it != tasks_.end()) {
            BatchTask t = refused(tid + "#dup-" + std::to_string(batch_seq_) + "-" + std::to_string(idx), label,
                                  "duplicate task id '" + tid + "' already exists (state=" +
                                      std::string(state_name(it->second.state)) + ")",
                                  "use a distinct id or inspect '" + tid + "' with action=status");
            t.placement = placement;
            t.model = model;
            out.submitted.push_back(add(std::move(t)).id);
            continue;
        }
        const std::string effort = strip(str_field(item, "effort"));
        if (!effort.empty() && !effort_word(effort)) {
            BatchTask t = refused(tid, label, "effort '" + first_chars(effort, 16, cut) + "' is not an effort level",
                                  "give an effort the model offers (low, medium, high, ...), or none for medium");
            t.placement = placement;
            t.model = model;
            out.submitted.push_back(add(std::move(t)).id);
            continue;
        }
        const JsonValue* prompt = item.get("prompt");
        const std::string prompt_s = (prompt && prompt->is_string()) ? strip(*prompt->as_string()) : std::string();
        if (prompt_s.empty()) {
            BatchTask t = refused(tid, label, "missing or empty prompt", "provide a non-empty prompt for this task");
            t.placement = placement;
            t.model = model;
            out.submitted.push_back(add(std::move(t)).id);
            continue;
        }
        BatchTask t;
        t.id = tid;
        t.batch_id = batch_id;
        t.label = label;
        t.prompt = prompt_s;
        t.placement = placement;
        t.model = model;
        t.effort = effort;
        t.state = TaskState::Queued;
        t.reason = "queued for dispatch";
        t.next_step = "automatic refill will start it when a slot opens";
        t.created_at = now;
        add(std::move(t));
        queue_.push_back(tid);
        out.submitted.push_back(tid);
    }
    out.promoted = refill();
    return Status::ok();
}

std::vector<std::string> GrokBatchState::refill() {
    if (stopped_) return {};
    std::vector<std::string> promoted;
    const unsigned cap = effective_capacity();
    const double now = clock_();
    std::size_t active = active_count();
    while (!queue_.empty() && active < cap) {
        const std::string id = queue_.front();
        queue_.pop_front();
        auto it = tasks_.find(id);
        if (it == tasks_.end() || it->second.state != TaskState::Queued) continue;
        BatchTask& t = it->second;
        t.state = TaskState::Working;
        t.reason.clear();
        t.next_step.clear();
        t.started_at = now;
        if (!first_started_at_) first_started_at_ = now;
        promoted.push_back(id);
        ++active;
    }
    for (const auto& id : queue_) {
        auto it = tasks_.find(id);
        if (it != tasks_.end() && it->second.state == TaskState::Queued) {
            it->second.reason = "at concurrency limit (" + std::to_string(active) + "/" + std::to_string(cap) + ")";
            it->second.next_step = "queued for automatic refill as running children finish";
        }
    }
    return promoted;
}

void GrokBatchState::mark_waiting(std::string_view id, std::string_view reason, std::string_view next_step) {
    auto it = tasks_.find(id);
    if (it == tasks_.end() || is_terminal(it->second.state)) return;
    it->second.state = TaskState::Waiting;
    it->second.reason = std::string(reason);
    it->second.next_step =
        next_step.empty() ? "waiting for external response or tool call to finish" : std::string(next_step);
}

void GrokBatchState::mark_working(std::string_view id) {
    auto it = tasks_.find(id);
    if (it == tasks_.end() || is_terminal(it->second.state)) return;
    it->second.state = TaskState::Working;
    it->second.reason.clear();
    it->second.next_step.clear();
}

std::vector<std::string> GrokBatchState::complete(std::string_view id, std::string_view result) {
    auto it = tasks_.find(id);
    if (it == tasks_.end() || is_terminal(it->second.state)) return {};
    BatchTask& t = it->second;
    t.state = TaskState::Finished;
    t.reason.clear();
    t.next_step.clear();
    bool cut = false;
    std::string text = first_chars(strip(result), kMaxResultChars, cut);
    if (cut) text += "\n...[truncated]";
    t.result = std::move(text);
    t.finished_at = clock_();
    return refill();
}

std::vector<std::string> GrokBatchState::refuse(std::string_view id, std::string_view reason,
                                                std::string_view next_step) {
    auto it = tasks_.find(id);
    if (it == tasks_.end() || is_terminal(it->second.state)) return {};
    BatchTask& t = it->second;
    t.state = TaskState::Refused;
    t.reason = std::string(reason);
    t.next_step = next_step.empty() ? "fix the failure cause and resubmit with a new id" : std::string(next_step);
    t.finished_at = clock_();
    return refill();
}

std::vector<std::string> GrokBatchState::cancel(std::string_view task_id, std::string_view batch_id,
                                                std::string_view reason) {
    std::vector<std::string> to_terminate;
    const double now = clock_();
    for (const auto& id : order_) {
        BatchTask& t = tasks_.at(id);
        if (!task_id.empty() && t.id != task_id) continue;
        if (!batch_id.empty() && t.batch_id != batch_id) continue;
        if (is_terminal(t.state)) continue;
        if (is_active(t.state)) to_terminate.push_back(id);
        t.state = TaskState::Cancelled;
        t.reason = std::string(reason);
        t.next_step = "resubmit with a new id if still needed";
        t.finished_at = now;
    }
    std::deque<std::string> kept;
    for (const auto& id : queue_) {
        if (tasks_.at(id).state == TaskState::Queued) kept.push_back(id);
    }
    queue_ = std::move(kept);
    (void)refill();  // the runner starts what this promoted (GrokBatchRunner::launch_unstarted)
    return to_terminate;
}

std::vector<std::string> GrokBatchState::stop(std::string_view reason) {
    stopped_ = true;
    return cancel({}, {}, reason);
}

std::vector<std::string> GrokBatchState::reconcile_clear(std::string_view reason) {
    auto ids = cancel({}, {}, reason);
    stopped_ = false;
    return ids;
}

JsonValue GrokBatchState::to_record(std::string_view conversation) const {
    JsonValue::Array tasks;
    for (const auto& id : order_) {
        const BatchTask& t = tasks_.at(id);
        JsonValue::Object o;
        o["id"] = t.id;
        o["batch_id"] = t.batch_id;
        o["label"] = t.label;
        o["placement"] = t.placement;
        o["model"] = t.model;
        o["effort"] = t.effort;
        o["state"] = std::string(state_name(t.state));
        o["reason"] = t.reason;
        o["next_step"] = t.next_step;
        o["result"] = t.result;
        o["created_at"] = t.created_at;
        o["started_at"] = opt_time(t.started_at);
        o["finished_at"] = opt_time(t.finished_at);
        tasks.emplace_back(std::move(o));
    }
    JsonValue::Object r;
    r["format"] = std::string(kLedgerFormat);
    r["version"] = kLedgerVersion;
    r["conversation"] = std::string(conversation);
    r["saved_at"] = clock_();
    r["batch_seq"] = JsonValue(static_cast<std::uint64_t>(batch_seq_));
    r["task_seq"] = JsonValue(static_cast<std::uint64_t>(task_seq_));
    r["limit"] = JsonValue(static_cast<std::uint64_t>(limit_));
    r["stopped"] = stopped_;
    r["first_started_at"] = opt_time(first_started_at_);
    r["tasks"] = JsonValue(std::move(tasks));
    return JsonValue(std::move(r));
}

std::vector<std::string> GrokBatchState::restore(const JsonValue& record) {
    const double shift = clock_() - record.get_double("saved_at").value_or(0.0);
    auto moved = [&](const JsonValue* v) -> std::optional<double> {
        if (!v || v->is_null()) return std::nullopt;
        return v->as_double().value_or(0.0) + shift;
    };
    tasks_.clear();
    order_.clear();
    queue_.clear();
    batch_seq_ = std::max<std::uint64_t>(batch_seq_, record.get_u64("batch_seq").value_or(0));
    task_seq_ = std::max<std::uint64_t>(task_seq_, record.get_u64("task_seq").value_or(0));
    limit_ = static_cast<unsigned>(std::min<std::uint64_t>(record.get_u64("limit").value_or(1), max_subagents_));
    stopped_ = record.get_bool("stopped").value_or(false);
    first_started_at_ = moved(record.get("first_started_at"));
    const double now = clock_();
    std::size_t lost = 0;
    std::vector<std::string> running;
    for (const JsonValue& item : *record.get("tasks")->as_array()) {
        BatchTask t;
        t.id = str_field(item, "id");
        t.batch_id = str_field(item, "batch_id");
        t.label = str_field(item, "label");
        t.placement = str_field(item, "placement");
        t.model = str_field(item, "model");
        t.effort = str_field(item, "effort");  // a ledger before v1.0.80 has none
        t.state = parse_state(str_field(item, "state")).value_or(TaskState::Cancelled);
        t.reason = str_field(item, "reason");
        t.next_step = str_field(item, "next_step");
        t.result = str_field(item, "result");
        t.created_at = moved(item.get("created_at")).value_or(now);
        t.started_at = moved(item.get("started_at"));
        t.finished_at = moved(item.get("finished_at"));
        if (!is_terminal(t.state)) {
            const bool was_running = is_active(t.state);
            if (was_running) running.push_back(t.id);
            t.reason = std::string(was_running ? kLostRunning : kLostQueued);
            t.state = TaskState::Cancelled;
            t.next_step = std::string(kLostNext);
            t.finished_at = now;
            ++lost;
        }
        add(std::move(t));
    }
    if (!order_.empty()) {
        restart_note_ = "Driver restart: " + std::to_string(order_.size()) +
                        " tasks restored from the saved ledger; " + std::to_string(lost) +
                        " of them were queued or running and are lost (cancelled, reason lost: ...)";
        restart_health_ = "restored after a driver restart (" + std::to_string(lost) + " lost)";
    }
    return running;
}

void GrokBatchState::unread(std::string_view why) {
    restart_note_ = "Driver restart: the saved batch ledger was not read (" + std::string(why) +
                    "); tasks submitted before the restart are not known";
    restart_health_ = "saved ledger not read";
}

std::optional<double> GrokBatchState::throughput_per_min() const {
    std::size_t done = 0;
    for (const auto& id : order_) {
        const BatchTask& t = tasks_.at(id);
        done += t.state == TaskState::Finished && t.finished_at.has_value();
    }
    if (!done || !first_started_at_) return std::nullopt;
    const double elapsed = std::max(0.001, clock_() - *first_started_at_);
    return static_cast<double>(done) * 60.0 / elapsed;
}

bool GrokBatchState::matches(const BatchTask& t, std::string_view batch_id, std::string_view task_id) const {
    return (batch_id.empty() || t.batch_id == batch_id) && (task_id.empty() || t.id == task_id);
}

std::vector<std::string> GrokBatchState::ledger_lines() const {
    std::vector<std::string> lines;
    if (!restart_note_.empty()) lines.push_back(restart_note_);
    if (!save_problem_.empty()) {
        lines.push_back("Ledger: not saved (" + save_problem_ + "); a driver restart would lose this batch state");
    }
    return lines;
}

std::string GrokBatchState::format_status(std::string_view batch_id, std::string_view task_id, bool include_results,
                                          std::size_t max_lines) const {
    const Counts c = counts(batch_id);
    const std::size_t active = c.working + c.waiting;
    const unsigned cap = effective_capacity();
    std::vector<std::string> lines = {
        "Supported depth: " + std::to_string(kSupportedDepth) +
            " (flat batch dispatch; nexus-worker children cannot spawn children)",
        "Effective capacity: " + std::to_string(active) + "/" + std::to_string(cap) +
            " batch active (configured ceiling " + std::to_string(max_subagents_) + ", native " +
            std::to_string(native_running_) + ", batch limit " + std::to_string(limit_) + ")",
        "Counts: queued=" + std::to_string(c.queued) + " working=" + std::to_string(c.working) +
            " waiting=" + std::to_string(c.waiting) + " finished=" + std::to_string(c.finished) +
            " refused=" + std::to_string(c.refused) + " cancelled=" + std::to_string(c.cancelled),
        "Remote shell jobs: " + std::to_string(remote_shell_jobs_) + " (tracked separately from child sessions)",
    };
    if (auto rate = throughput_per_min()) {
        lines.push_back("Throughput: " + std::to_string(c.finished) + " finished (" + fmt1(*rate) + "/min)");
    }
    if (stopped_) lines.push_back("State: stopped (refill halted; completed results preserved)");
    for (auto& l : ledger_lines()) lines.push_back(std::move(l));

    std::vector<const BatchTask*> matching;
    for (const auto& id : order_) {
        const BatchTask& t = tasks_.at(id);
        if (matches(t, batch_id, task_id)) matching.push_back(&t);
    }
    if (matching.empty()) {
        lines.emplace_back("Tasks: none");
        return join(lines);
    }
    const std::size_t shown = std::min(matching.size(), max_lines);
    for (std::size_t i = 0; i < shown; ++i) {
        const BatchTask& t = *matching[i];
        std::string line = "- " + t.id + " [" + std::string(state_name(t.state)) + "] batch=" + t.batch_id +
                           " placement=" + t.placement + " label=" + py_repr(t.label);
        if (t.started_at && t.finished_at) line += " (" + fmt1(*t.finished_at - *t.started_at) + "s)";
        if (!t.reason.empty()) line += " reason=" + t.reason;
        if (!t.next_step.empty()) line += " next=" + t.next_step;
        lines.push_back(std::move(line));
        if (include_results && t.state == TaskState::Finished && !t.result.empty()) {
            bool cut = false;
            std::string preview = first_chars(t.result, 400, cut);
            if (cut) preview += "...";
            lines.push_back("  result: " + preview);
        }
    }
    if (matching.size() > shown) {
        lines.push_back("... (" + std::to_string(matching.size() - shown) +
                        " more tasks omitted; filter by batch_id or task_id)");
    }
    return join(lines);
}

std::string GrokBatchState::format_results(std::string_view batch_id, std::string_view task_id) const {
    std::vector<const BatchTask*> finished, failed;
    std::size_t pending = 0;
    for (const auto& id : order_) {
        const BatchTask& t = tasks_.at(id);
        if (!matches(t, batch_id, task_id)) continue;
        if (t.state == TaskState::Finished) finished.push_back(&t);
        else if (t.state == TaskState::Refused || t.state == TaskState::Cancelled) failed.push_back(&t);
        else ++pending;
    }
    std::vector<std::string> lines = {
        "Completed results: " + std::to_string(finished.size()) + " finished, " + std::to_string(pending) +
            " still active/queued, " + std::to_string(failed.size()) + " refused/cancelled",
        "Remote shell jobs: " + std::to_string(remote_shell_jobs_) + " (separate)",
    };
    for (auto& l : ledger_lines()) lines.push_back(std::move(l));
    for (const BatchTask* t : finished) {
        lines.push_back("=== " + t->id + " (" + t->label + ") [placement=" + t->placement + "] ===");
        lines.push_back(t->result.empty() ? "(empty output)" : t->result);
    }
    for (const BatchTask* t : failed) {
        lines.push_back("=== " + t->id + " (" + t->label + ") [" + std::string(state_name(t->state)) +
                        "] reason=" + t->reason + "; next=" + t->next_step + " ===");
    }
    return join(lines);
}

std::string GrokBatchState::health_line() const {
    const Counts c = counts();
    std::string out = "Grok batch: depth " + std::to_string(kSupportedDepth) + "; batch " +
                      std::to_string(c.working + c.waiting) + "/" + std::to_string(effective_capacity()) +
                      " active (queued " + std::to_string(c.queued) + ", finished " + std::to_string(c.finished) +
                      ", refused " + std::to_string(c.refused) + "); remote shell jobs " +
                      std::to_string(remote_shell_jobs_);
    if (!restart_health_.empty()) out += "; " + restart_health_;
    if (!save_problem_.empty()) out += "; ledger not saved";
    return out + ".";
}

// ---------------------------------------------------------------------------------------------------------------
// The ledger

bool valid_conversation(std::string_view c) {
    if (c.empty() || c.size() > 128) return false;
    auto alnum = [](char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
    };
    if (!alnum(c[0])) return false;
    for (char ch : c) {
        if (!alnum(ch) && ch != '.' && ch != '_' && ch != '-') return false;
    }
    return true;
}

namespace {

bool is_number(const JsonValue* v, bool optional) {
    if (!v || v->is_null()) return optional;
    if (!v->is_number()) return false;
    const double d = v->as_double().value_or(0.0);
    return std::isfinite(d) && std::fabs(d) < 1e15;
}

bool is_count(const JsonValue* v) { return v && v->is_int() && v->as_i64().value_or(-1) >= 0; }

} // namespace

Status check_ledger(const JsonValue& r, std::string_view conversation) {
    if (!r.is_object() || r.get_str("format") != std::optional<std::string>(std::string(kLedgerFormat))) {
        return Status::refused("not a batch ledger the driver wrote");
    }
    const JsonValue* version = r.get("version");
    if (!version || !version->is_int() || version->as_i64() != kLedgerVersion) {
        return Status::refused("a ledger of version " + (version ? version->dump() : std::string("None")) +
                               ", which this driver does not read");
    }
    if (r.get_str("conversation") != std::optional<std::string>(std::string(conversation))) {
        return Status::refused("a ledger of another conversation");
    }
    for (const char* key : {"batch_seq", "task_seq", "limit"}) {
        if (!is_count(r.get(key))) return Status::refused(std::string("a malformed ledger (") + key + ")");
    }
    const JsonValue* stopped = r.get("stopped");
    const JsonValue* tasks = r.get("tasks");
    if (r.get_i64("limit").value_or(0) < 1 || !stopped || !stopped->is_bool() || !is_number(r.get("saved_at"), false) ||
        !is_number(r.get("first_started_at"), true) || !tasks || !tasks->is_array()) {
        return Status::refused("a malformed ledger");
    }
    std::set<std::string> seen;
    for (const JsonValue& item : *tasks->as_array()) {
        bool ok = item.is_object();
        for (const char* k : {"id", "batch_id", "label", "placement", "model", "state", "reason", "next_step", "result"}) {
            ok = ok && field(item, k) && field(item, k)->is_string();
        }
        ok = ok && parse_state(str_field(item, "state")).has_value() && !seen.count(str_field(item, "id")) &&
             is_number(item.get("created_at"), false) && is_number(item.get("started_at"), true) &&
             is_number(item.get("finished_at"), true);
        if (!ok) return Status::refused("a malformed ledger (a task)");
        seen.insert(str_field(item, "id"));
    }
    return Status::ok();
}

#if !defined(_WIN32)

namespace {

constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

std::string errno_text(const char* what) { return std::string(what) + ": " + std::strerror(errno); }

// The ledger directory, opened with no link followed, only when it is the driver's own and private (0700): fd -1 and
// Ok when it is not there and `create` is false.
Status ledger_dir(std::string_view home, bool create, int& fd) {
    fd = -1;
    const int parent = ::open(std::string(home).c_str(), kDirFlags);
    if (parent < 0) return Status::failed(errno_text("the account home"));
    const std::string name(kLedgerDir);
    if (create && ::mkdirat(parent, name.c_str(), 0700) != 0 && errno != EEXIST) {
        const Status s = Status::failed(errno_text("its ledger directory"));
        ::close(parent);
        return s;
    }
    const int d = ::openat(parent, name.c_str(), kDirFlags);
    const int err = errno;
    ::close(parent);
    if (d < 0) {
        if (err == ENOENT && !create) return Status::ok();
        return Status::refused("its directory " + name + " is not a directory of the driver's own");
    }
    struct stat info {};
    if (::fstat(d, &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() || (info.st_mode & 077) != 0) {
        ::close(d);
        return Status::refused("its directory " + name + " is not the driver's own private directory");
    }
    fd = d;
    return Status::ok();
}

std::string temp_name() {
    static const char hex[] = "0123456789abcdef";
    std::random_device rd;
    std::string out = ".nexus-";
    for (int i = 0; i < 24; ++i) out += hex[rd() & 15u];
    return out;
}

} // namespace

Status save_ledger(std::string_view home, const JsonValue& record) {
    const std::string conversation = record.get_str("conversation").value_or("");
    if (!valid_conversation(conversation)) return Status::refused("invalid conversation id for the batch ledger");
    const std::string name = conversation + ".json";
    const std::string data = record.dump();
    int dir = -1;
    Status s = ledger_dir(home, true, dir);
    if (!s.is_ok()) return s;
    const std::string tmp = temp_name();
    const int w = ::openat(dir, tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (w < 0) {
        s = Status::failed(errno_text("a new ledger file"));
        ::close(dir);
        return s;
    }
    bool ok = ::fchmod(w, 0600) == 0;
    std::size_t off = 0;
    while (ok && off < data.size()) {
        const ssize_t n = ::write(w, data.data() + off, data.size() - off);
        if (n < 0 && errno == EINTR) continue;
        ok = n > 0;
        if (ok) off += static_cast<std::size_t>(n);
    }
    ok = ok && ::fsync(w) == 0;
    if (!ok) s = Status::failed(errno_text("writing the ledger"));
    ::close(w);
    if (ok && ::renameat(dir, tmp.c_str(), dir, name.c_str()) != 0) s = Status::failed(errno_text("renaming the ledger"));
    (void)::unlinkat(dir, tmp.c_str(), 0);
    ::close(dir);
    return s;
}

Status load_ledger(std::string_view home, std::string_view conversation, JsonValue& out, bool& found) {
    found = false;
    if (!valid_conversation(conversation)) return Status::refused("invalid conversation id for the batch ledger");
    const std::string name = std::string(conversation) + ".json";
    int dir = -1;
    Status s = ledger_dir(home, false, dir);
    if (!s.is_ok()) return s;
    if (dir < 0) return Status::ok();
    const int r = ::openat(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    const int err = errno;
    ::close(dir);
    if (r < 0) {
        if (err == ENOENT) return Status::ok();
        return Status::refused("not a file of the driver's own (a link)");
    }
    struct stat info {};
    if (::fstat(r, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != ::geteuid() || info.st_nlink != 1) {
        ::close(r);
        return Status::refused("not a file of the driver's own");
    }
    if ((info.st_mode & 07777) != 0600) {
        char mode[16];
        std::snprintf(mode, sizeof mode, "%04o", static_cast<unsigned>(info.st_mode & 07777));
        ::close(r);
        return Status::refused(std::string("its mode is ") + mode + ", not the driver's private 0600");
    }
    std::string data;
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(r, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            s = Status::failed(errno_text("reading the ledger"));
            ::close(r);
            return s;
        }
        if (n == 0) break;
        data.append(buf, static_cast<std::size_t>(n));
        if (data.size() > kLedgerMaxBytes) {
            ::close(r);
            return Status::refused("larger than a ledger the driver writes");
        }
    }
    ::close(r);
    JsonValue record;
    if (!parse_json(data, record, kLedgerMaxBytes + 1).is_ok()) {
        return Status::refused("not a batch ledger the driver wrote (not JSON)");
    }
    s = check_ledger(record, conversation);
    if (!s.is_ok()) return s;
    out = std::move(record);
    found = true;
    return Status::ok();
}

#else  // _WIN32: no Grok on Windows; the ledger is said not kept, never silently.

Status save_ledger(std::string_view, const JsonValue&) {
    return Status::refused("the batch ledger is not kept on Windows");
}

Status load_ledger(std::string_view, std::string_view, JsonValue&, bool& found) {
    found = false;
    return Status::ok();
}

#endif

// ---------------------------------------------------------------------------------------------------------------
// The sweep

std::vector<std::int64_t> orphaned_workers(const std::vector<ProcRow>& rows, std::string_view marker,
                                           std::string_view driver_marker, std::int64_t server) {
    std::map<std::int64_t, const std::string*> commands;
    for (const auto& r : rows) commands[r.pid] = &r.command;
    const std::string needle = "--agent-profile " + std::string(marker);
    std::vector<std::int64_t> groups;
    for (const auto& r : rows) {
        if (r.pid != r.pgid || r.command.find(needle) == std::string::npos) continue;
        if (server != 0) {
            if (r.ppid != server) groups.push_back(r.pgid);
            continue;
        }
        auto parent = commands.find(r.ppid);
        if (parent != commands.end() && parent->second->find(driver_marker) != std::string::npos) continue;
        groups.push_back(r.pgid);
    }
    return groups;
}

int end_orphaned_workers(std::string_view home, std::string_view driver_marker, std::int64_t server) {
#if defined(_WIN32)
    (void)home;
    (void)driver_marker;
    (void)server;
    return 0;
#else
    char real[4096];
    const std::string h(home);
    const std::string base = ::realpath(h.c_str(), real) ? std::string(real) : h;
    const std::string marker = base + "/" + std::string(kWorkerProfile);
    FILE* ps = ::popen("/bin/ps -axo pid=,ppid=,pgid=,command=", "r");
    if (!ps) {
        std::fprintf(stderr, "nexus-driver: grok batch: no process table read for left workers: %s\n",
                     std::strerror(errno));
        return 0;
    }
    std::vector<ProcRow> rows;
    char line[8192];
    while (std::fgets(line, sizeof line, ps)) {
        long long pid = 0, ppid = 0, pgid = 0;
        int used = 0;
        if (std::sscanf(line, " %lld %lld %lld %n", &pid, &ppid, &pgid, &used) == 3) {
            std::string cmd(line + used);
            while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r')) cmd.pop_back();
            rows.push_back({pid, ppid, pgid, cmd});
        }
    }
    (void)::pclose(ps);
    int ended = 0;
    for (std::int64_t g : orphaned_workers(rows, marker, driver_marker, server)) {
        if (g > 1 && ::killpg(static_cast<pid_t>(g), SIGKILL) == 0) ++ended;
    }
    if (ended) {
        std::fprintf(stderr, "nexus-driver: grok batch: ended %d worker(s) a previous driver left running\n", ended);
    }
    return ended;
#endif
}

// ---------------------------------------------------------------------------------------------------------------
// The session/new constructor, the permission check and a worker's ACP conversation

JsonValue acp_session_params(std::string_view cwd, const McpCommand* mcp) {
    JsonValue::Array servers;
    if (mcp) {
        JsonValue::Array args;
        for (const auto& a : mcp->args) args.emplace_back(a);
        JsonValue::Object s;
        s["name"] = "nexus_project";
        s["command"] = mcp->command;
        s["args"] = JsonValue(std::move(args));
        s["env"] = JsonValue::array();
        servers.emplace_back(std::move(s));
    }
    JsonValue::Object p;
    p["cwd"] = std::string(cwd);
    p["mcpServers"] = JsonValue(std::move(servers));
    return JsonValue(std::move(p));
}

JsonValue grok_permission_outcome(const JsonValue& params, std::string_view session,
                                  const std::set<std::string>& tools) {
    static const JsonValue kEmpty = JsonValue::object();
    const JsonValue* call = params.get("toolCall");
    if (!call || !call->is_object()) call = &kEmpty;
    const JsonValue* args = call->get("args");
    if (!args || !args->is_object()) args = &kEmpty;
    const JsonValue* name = call->get("name");
    const std::string* name_s = name ? name->as_string() : nullptr;
    const bool name_none = !name || name->is_null();
    bool registered = false;
    if (name_s) {
        for (const auto& t : tools) registered = registered || *name_s == "mcp_nexus_project_" + t;
    }
    const JsonValue* raw = call->get("rawInput");
    if (name_s && *name_s == "call_mcp_tool") {
        const auto tool = args->get_str("ToolName");
        registered = args->get_str("ServerName") == std::optional<std::string>("nexus_project") && tool &&
                     tools.count(*tool) && raw && *raw == *args;
    }
    const JsonValue* meta = call->get("_meta");
    const JsonValue* xtool = (meta && meta->is_object()) ? meta->get("x.ai/tool") : nullptr;
    if (name_none && raw && raw->is_object() && raw->get_str("variant") == std::optional<std::string>("UseTool") &&
        meta && meta->is_object()) {
        const auto tool_name = raw->get_str("tool_name");
        bool served = false;
        if (tool_name) {
            for (const auto& t : tools) served = served || *tool_name == "nexus_project__" + t || *tool_name == t;
        }
        registered = xtool && xtool->is_object() &&
                     xtool->get_str("name") == std::optional<std::string>("use_tool") && served;
    }
    // A worker cannot start a sub-agent (depth 1): its task tool is never registered here.
    const bool allowed = !session.empty() && params.get_str("sessionId") == std::optional<std::string>(session) &&
                         registered;
    const char* kind = allowed ? "allow_once" : "reject_once";
    if (const JsonValue* options = params.get("options"); options && options->is_array()) {
        for (const JsonValue& o : *options->as_array()) {
            const auto id = o.get_str("optionId");
            if (o.get_str("kind") == std::optional<std::string>(kind) && id) {
                JsonValue::Object out;
                out["outcome"] = "selected";
                out["optionId"] = *id;
                return JsonValue(std::move(out));
            }
        }
    }
    JsonValue::Object out;
    out["outcome"] = "cancelled";
    return JsonValue(std::move(out));
}

namespace {
// The name of the call a permission outcome refused, nothing when it was allowed (v1 grok_batch.py refused_tool).
std::optional<std::string> refused_tool(const JsonValue& params, const JsonValue& outcome) {
    if (const JsonValue* options = params.get("options"); options && options->is_array()) {
        for (const JsonValue& o : *options->as_array()) {
            if (outcome.get_str("optionId") && o.get_str("optionId") == outcome.get_str("optionId") &&
                o.get_str("kind") == std::optional<std::string>("allow_once")) {
                return std::nullopt;
            }
        }
    }
    static const JsonValue kEmpty = JsonValue::object();
    const auto in = [](const JsonValue& v, const char* key) -> const JsonValue& {
        const JsonValue* found = v.is_object() ? v.get(key) : nullptr;
        return found && found->is_object() ? *found : kEmpty;
    };
    const JsonValue& call = in(params, "toolCall");
    std::string name = str_field(in(call, "rawInput"), "tool_name");
    if (name.empty()) name = str_field(call, "name");
    if (name.empty()) name = str_field(in(in(call, "_meta"), "x.ai/tool"), "name");
    if (name.empty()) name = str_field(call, "title");
    if (name.empty()) name = "an unnamed tool";
    std::string line;  // on one line
    for (const char c : name) {
        const bool space = c == ' ' || (c >= '\t' && c <= '\r');
        if (!space) line += c;
        else if (line.empty() || line.back() != ' ') line += ' ';
    }
    bool cut = false;
    return first_chars(line, 120, cut);
}
} // namespace

GrokWorkerSession::GrokWorkerSession(std::string room, std::optional<McpCommand> mcp,
                                     std::set<std::string> served_tools, std::string model, std::string effort,
                                     std::string prompt)
    : room_(std::move(room)), mcp_(std::move(mcp)), served_tools_(std::move(served_tools)),
      model_(std::move(model)), effort_(std::move(effort)), prompt_(std::move(prompt)) {}

std::string GrokWorkerSession::request(std::string_view method, JsonValue params) {
    awaiting_ = ++next_id_;
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = JsonValue(awaiting_);
    o["method"] = std::string(method);
    o["params"] = std::move(params);
    return JsonValue(std::move(o)).dump();
}

std::string GrokWorkerSession::set_option(std::string_view id, const std::string& value) {
    JsonValue::Object p;
    p["sessionId"] = sid_;
    p["configId"] = std::string(id);
    p["value"] = value;
    return request("session/set_config_option", JsonValue(std::move(p)));
}

std::string GrokWorkerSession::prompt_or_effort() {
    if (phase_ != Phase::Effort && !effort_.empty()) {
        phase_ = Phase::Effort;
        return set_option("reasoning_effort", effort_);
    }
    phase_ = Phase::Prompt;
    JsonValue::Object text;
    text["type"] = "text";
    text["text"] = prompt_;
    JsonValue::Array parts;
    parts.emplace_back(std::move(text));
    JsonValue::Object p;
    p["sessionId"] = sid_;
    p["prompt"] = JsonValue(std::move(parts));
    return request("session/prompt", JsonValue(std::move(p)));
}

std::string GrokWorkerSession::stopped_reason(const JsonValue& answer) const {
    std::string out = std::string(kWorkerStopped) + ": " + answer.get_str("stopReason").value_or("no stopReason") +
                      " after " + std::to_string(ran_) + " tool call(s) ran";
    for (std::size_t i = 0; i < refused_.size(); ++i) out += (i ? ", " : "; nexus refused ") + refused_[i];
    const std::string said = strip(chunks_);
    if (said.empty()) return out;
    // Its last 300 characters (v1 said[-300:]).
    std::size_t at = said.size();
    for (int n = 0; at > 0 && n < 300; ++n) {
        do --at;
        while (at > 0 && (static_cast<unsigned char>(said[at]) & 0xC0u) == 0x80u);
    }
    return out + "; its last words: " + said.substr(at);
}

std::string GrokWorkerSession::begin() {
    phase_ = Phase::Init;
    JsonValue::Object p;
    p["protocolVersion"] = 1;
    p["clientCapabilities"] = JsonValue::object();
    return request("initialize", JsonValue(std::move(p)));
}

GrokWorkerSession::Event GrokWorkerSession::feed(std::string_view line, std::vector<std::string>& write_out) {
    Event none;
    if (phase_ == Phase::Done) return none;
    JsonValue msg;
    if (!parse_json(line, msg).is_ok() || !msg.is_object()) return none;
    const JsonValue* id = msg.get("id");
    const auto method = msg.get_str("method");
    if (id && !id->is_null() && !method) {
        if (id->as_u64() != std::optional<std::uint64_t>(awaiting_)) return none;
        if (const JsonValue* err = msg.get("error")) {
            if (phase_ == Phase::Model || phase_ == Phase::Effort) {
                // One the worker does not take: it runs on its own model, at its type's effort (medium), as in v1.
                write_out.push_back(prompt_or_effort());
                return none;
            }
            phase_ = Phase::Done;
            return {Event::Kind::Failed, err->dump()};
        }
        const JsonValue* result = msg.get("result");
        static const JsonValue kEmpty = JsonValue::object();
        if (!result || result->is_null()) result = &kEmpty;
        switch (phase_) {
            case Phase::Init:
                phase_ = Phase::SessionNew;
                // The parent's session's constructor, so the two never drift.
                write_out.push_back(request("session/new", acp_session_params(room_, mcp_ ? &*mcp_ : nullptr)));
                return none;
            case Phase::SessionNew: {
                const auto sid = result->get_str("sessionId");
                if (!sid || sid->empty()) {
                    phase_ = Phase::Done;
                    return {Event::Kind::Failed, "grok worker returned no sessionId"};
                }
                sid_ = *sid;
                if (!model_.empty()) {
                    phase_ = Phase::Model;
                    write_out.push_back(set_option("model", model_));
                    return none;
                }
                [[fallthrough]];
            }
            case Phase::Model:
            case Phase::Effort:
                write_out.push_back(prompt_or_effort());
                return none;
            case Phase::Prompt:
                phase_ = Phase::Done;
                if (result->get_str("stopReason") != std::optional<std::string>("end_turn")) {
                    return {Event::Kind::Failed, stopped_reason(*result)};
                }
                return {Event::Kind::Finished, strip(chunks_)};
            case Phase::Done:
                return none;
        }
        return none;
    }
    const JsonValue* params = msg.get("params");
    static const JsonValue kEmpty = JsonValue::object();
    if (!params || !params->is_object()) params = &kEmpty;
    if (method == std::optional<std::string>("session/request_permission") && id && !id->is_null()) {
        JsonValue::Object result;
        JsonValue outcome = grok_permission_outcome(*params, sid_, served_tools_);
        if (const auto tool = refused_tool(*params, outcome);
            tool && std::find(refused_.begin(), refused_.end(), *tool) == refused_.end()) {
            refused_.push_back(*tool);
        }
        result["outcome"] = std::move(outcome);
        JsonValue::Object o;
        o["jsonrpc"] = "2.0";
        o["id"] = *id;
        o["result"] = JsonValue(std::move(result));
        write_out.push_back(JsonValue(std::move(o)).dump());
        return none;
    }
    if (method == std::optional<std::string>("session/update")) {
        const JsonValue* update = params->get("update");
        if (!update || !update->is_object()) return none;
        const auto kind = update->get_str("sessionUpdate");
        if (kind == std::optional<std::string>("agent_message_chunk")) {
            const JsonValue* content = update->get("content");
            if (content && content->is_object()) {
                if (auto t = content->get_str("text")) chunks_ += *t;
            }
        } else if (kind == std::optional<std::string>("tool_call")) {
            std::string title = update->get_str("title").value_or("");
            if (title.empty()) title = update->get_str("name").value_or("");
            if (title.empty()) title = "tool call";
            return {Event::Kind::Waiting, "running " + title};
        } else if (kind == std::optional<std::string>("tool_call_update") &&
                   update->get_str("status") == std::optional<std::string>("completed")) {
            ++ran_;
        }
    }
    return none;
}

GrokWorkerSession::Event GrokWorkerSession::eof() {
    if (phase_ == Phase::Done) return {};
    phase_ = Phase::Done;
    return {Event::Kind::Failed, std::string(kWorkerExited)};
}

std::optional<std::string> GrokWorkerSession::cancel_line() const {
    if (sid_.empty() || phase_ == Phase::Done) return std::nullopt;
    JsonValue::Object p;
    p["sessionId"] = sid_;
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["method"] = "session/cancel";
    o["params"] = JsonValue(std::move(p));
    return JsonValue(std::move(o)).dump();
}

Status build_grok_worker_launch_spec(const HarnessLaunchSpec& parent, std::string_view account_home,
                                     HarnessLaunchSpec& out) {
    if (parent.harness != Harness::Grok) return Status::refused("a Grok worker is started from a Grok launch");
    out = parent;
    const std::string profile = std::string(account_home) + "/" + std::string(kWorkerProfile);
    for (std::size_t i = 0; i + 1 < out.argv.size(); ++i) {
        if (out.argv[i] == "--agent-profile") {
            out.argv[i + 1] = profile;
            return Status::ok();
        }
    }
    return Status::refused("the parent's Grok launch names no --agent-profile");
}

// ---------------------------------------------------------------------------------------------------------------
// GrokBatchRunner

JsonValue ToolResult::to_json() const {
    JsonValue::Object block;
    block["type"] = "text";
    block["text"] = text;
    JsonValue::Array content;
    content.emplace_back(std::move(block));
    JsonValue::Object o;
    o["isError"] = is_error;
    o["content"] = JsonValue(std::move(content));
    return JsonValue(std::move(o));
}

GrokBatchRunner::GrokBatchRunner(unsigned max_subagents, GrokWorkerHost* host, Clock clock, Sweep sweep)
    : state_(max_subagents, std::move(clock)), host_(host), sweep_(std::move(sweep)) {}

void GrokBatchRunner::attach_ledger(std::string home, std::string conversation) {
    if (home.empty() || !valid_conversation(conversation)) {
        home_ = std::move(home);
        conversation_.clear();
        bound_ = false;
        return;
    }
    if (bound_ && home == home_ && conversation == conversation_) return;
    home_ = std::move(home);
    conversation_ = std::move(conversation);
    bound_ = true;
    if (state_.active_count() == 0) {
        JsonValue record;
        bool found = false;
        const Status s = load_ledger(home_, conversation_, record, found);
        if (!s.is_ok()) {
            state_.unread(s.message());
            std::fprintf(stderr, "nexus-driver: grok batch: the ledger of %s was not read: %s\n",
                         conversation_.c_str(), s.message().c_str());
        } else if (found) {
            const auto running = state_.restore(record);
            if (!running.empty() && sweep_) swept_ += sweep_(home_);
        }
    }
    notify();
}

void GrokBatchRunner::save() {
    if (!bound_) return;
    const Status s = save_ledger(home_, state_.to_record(conversation_));
    if (s.is_ok()) {
        state_.set_save_problem({});
        return;
    }
    const std::string problem = std::string(store::code_name(s.code())) + ": " + s.message();
    if (problem != state_.save_problem()) {
        std::fprintf(stderr, "nexus-driver: grok batch: the ledger of %s was not saved: %s\n", conversation_.c_str(),
                     problem.c_str());
    }
    state_.set_save_problem(problem);
}

void GrokBatchRunner::notify() {
    if (held_ != 0) {
        owed_ = true;
        return;
    }
    save();
    answer_waits(false);
    if (on_change_) on_change_();
}

void GrokBatchRunner::launch(const std::vector<std::string>& promoted) {
    pending_launches_.insert(pending_launches_.end(), promoted.begin(), promoted.end());
    if (launching_) return;
    launching_ = true;
    while (!pending_launches_.empty()) {
        std::string id = std::move(pending_launches_.front());
        pending_launches_.pop_front();
        const BatchTask* t = state_.task(id);
        if (!t || !is_active(t->state) || !jobs_.insert(id).second) continue;
        if (host_) {
            host_->start(*t);
        } else {
            worker_failed(id, "the Grok batch worker host is not bound to an active session");
        }
    }
    launching_ = false;
}

void GrokBatchRunner::set_native_running(unsigned n) {
    state_.set_native_running(n);
    launch(state_.refill());
    notify();
}

void GrokBatchRunner::launch_unstarted() {
    // A cancel's refill starts queued tasks in the state: their children start here, so no task shows working with no
    // child running it.
    std::vector<std::string> unstarted;
    for (const auto& id : state_.active_ids()) {
        if (!jobs_.count(id)) unstarted.push_back(id);
    }
    launch(unstarted);
}

void GrokBatchRunner::terminate(const std::vector<std::string>& ids) {
    for (const auto& id : ids) {
        if (jobs_.erase(id) && host_) host_->terminate(id);
    }
}

void GrokBatchRunner::worker_waiting(const std::string& id, std::string_view why) {
    if (!jobs_.count(id)) return;
    state_.mark_waiting(id, why);
    // Not saved: a restart finds a running task lost, whatever it was at.
    if (on_change_) on_change_();
}

void GrokBatchRunner::worker_finished(const std::string& id, std::string_view output) {
    if (!jobs_.erase(id)) return;
    launch(state_.complete(id, output));
    notify();
}

void GrokBatchRunner::worker_failed(const std::string& id, std::string_view cause) {
    if (!jobs_.erase(id)) return;
    launch(state_.refuse(id, "worker failed: " + std::string(cause),
                         "inspect the error, check nexus_health, and resubmit with a new id if needed"));
    notify();
}

void GrokBatchRunner::stop(std::string_view reason) {
    terminate(state_.stop(reason));
    notify();
}

void GrokBatchRunner::reconcile_clear(std::string_view reason) {
    terminate(state_.reconcile_clear(reason));
    launch_unstarted();
    notify();
}

void GrokBatchRunner::end(const EndHow& how) {
    if (how.kind == EndKind::Stop) stop(how.reason);
    else reconcile_clear(how.reason);
}

void GrokBatchRunner::poll() {
    const double now = state_.now();
    std::vector<std::string> late;
    for (const auto& id : jobs_) {
        const BatchTask* t = state_.task(id);
        if (task_timeout_ && t && t->started_at && now - *t->started_at >= *task_timeout_) late.push_back(id);
    }
    for (const auto& id : late) {
        jobs_.erase(id);
        if (host_) host_->terminate(id);
        launch(state_.refuse(id, "timed out: the worker ran past its " + fmt1(*task_timeout_) + "s task limit",
                             "split the task or resubmit with a new id"));
    }
    if (!late.empty()) {
        launch_unstarted();
        notify();
    }
    answer_waits(true);
}

bool GrokBatchRunner::wait_done(const PendingWait& w) const {
    bool unfinished = false;
    for (const auto& id : state_.order()) {
        const BatchTask* t = state_.task(id);
        if ((w.batch_id.empty() || t->batch_id == w.batch_id) && (w.task_id.empty() || t->id == w.task_id) &&
            !is_terminal(t->state)) {
            unfinished = true;
            break;
        }
    }
    if (!unfinished) return true;
    if (w.task_id.empty() && !w.all && state_.counts(w.batch_id).finished > w.finished_before) return true;
    return state_.now() >= w.deadline;
}

ToolResult GrokBatchRunner::wait_answer(const PendingWait& w) const {
    return {false, state_.format_status(w.batch_id, w.task_id, true)};
}

void GrokBatchRunner::answer_waits(bool) {
    std::vector<PendingWait> keep;
    std::vector<PendingWait> done;
    for (auto& w : waits_) (wait_done(w) ? done : keep).push_back(std::move(w));
    waits_ = std::move(keep);
    for (const auto& w : done) {
        if (w.complete) w.complete(wait_answer(w));
        else if (on_answer_) on_answer_(w.call_id, wait_answer(w));
    }
}

std::optional<ToolResult> GrokBatchRunner::handle_tool(const JsonValue& args, std::uint64_t call_id) {
    return dispatch_tool(args, call_id, {});
}

std::optional<ToolResult> GrokBatchRunner::handle_tool_with_reply(const JsonValue& args, Completion complete) {
    return dispatch_tool(args, 0, std::move(complete));
}

std::optional<ToolResult> GrokBatchRunner::dispatch_tool(const JsonValue& args_in, std::uint64_t call_id,
                                                       Completion complete) {
    static const JsonValue kEmpty = JsonValue::object();
    const JsonValue& args = args_in.is_object() ? args_in : kEmpty;
    const std::string action = args.get_str("action").value_or("");
    if (action != "submit" && action != "status" && action != "wait" && action != "results" && action != "cancel") {
        return ToolResult{true, "Invalid action: expected submit, status, wait, results, or cancel."};
    }
    const std::string batch_id = args.get_str("batch_id").value_or("");
    const std::string task_id = args.get_str("task_id").value_or("");

    if (action == "submit") {
        static const JsonValue kNull;
        const JsonValue* tasks = args.get("tasks");
        SubmitResult r;
        const Status s = state_.submit(tasks ? *tasks : kNull, args.get("limit"), default_model_, r);
        if (!s.is_ok()) return ToolResult{true, s.message()};
        launch(r.promoted);
        notify();  // Attempt to persist the updated ledger before answering.
        std::size_t refused = 0;
        for (const auto& id : r.submitted) refused += state_.task(id)->state == TaskState::Refused;
        std::string text = "Submitted batch " + r.batch_id + ": " + std::to_string(r.submitted.size() - refused) +
                           " accepted, " + std::to_string(refused) + " refused.\n";
        return ToolResult{false, text + state_.format_status(r.batch_id)};
    }
    if (action == "status") {
        return ToolResult{false, state_.format_status(batch_id, task_id, args.get_bool("includeResults").value_or(false))};
    }
    if (action == "results") return ToolResult{false, state_.format_results(batch_id, task_id)};
    if (action == "cancel") {
        const auto ids = state_.cancel(task_id, batch_id);
        terminate(ids);
        launch_unstarted();
        notify();
        return ToolResult{false, "Cancelled matching tasks (" + std::to_string(ids.size()) + " running stopped).\n" +
                                     state_.format_status(batch_id, task_id)};
    }
    // wait: no ceiling on timeoutSeconds (#2046)
    const JsonValue* timeout = args.get("timeoutSeconds");
    double wait_s = kDefaultWaitSeconds;
    if (timeout && timeout->is_number() && timeout->as_double().value_or(0.0) > 0) wait_s = *timeout->as_double();
    PendingWait w;
    w.call_id = call_id;
    w.complete = std::move(complete);
    w.batch_id = batch_id;
    w.task_id = task_id;
    w.all = args.get_bool("all").value_or(false);
    w.finished_before = state_.counts(batch_id).finished;
    w.deadline = state_.now() + wait_s;
    // Answered at once when nothing it waits for is unfinished; else when a change or the deadline ends it.
    bool unfinished = false;
    for (const auto& id : state_.order()) {
        const BatchTask* t = state_.task(id);
        if ((batch_id.empty() || t->batch_id == batch_id) && (task_id.empty() || t->id == task_id) &&
            !is_terminal(t->state)) {
            unfinished = true;
            break;
        }
    }
    if (!unfinished) return wait_answer(w);
    waits_.push_back(std::move(w));
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------------------------
// ProcessGrokWorkerHost

ProcessGrokWorkerHost::ProcessGrokWorkerHost(ProcessHost& host, HarnessLaunchSpec worker_spec, std::string room,
                                             std::optional<McpCommand> mcp, std::set<std::string> served_tools,
                                             std::vector<int> preserve_fds)
    : room_(room), mcp_(std::move(mcp)), served_tools_([tools = std::move(served_tools)] { return tools; }) {
    worker_spec.cwd = std::move(room);
    if (!mcp_) preserve_fds.clear();
    spawn_ = [&host, spec = std::move(worker_spec), fds = std::move(preserve_fds)](std::unique_ptr<ProcessHandle>& out) {
        return host.spawn(spec, fds, out);
    };
}

void ProcessGrokWorkerHost::set_session(std::string room, std::optional<McpCommand> mcp, std::string model) {
    room_ = std::move(room);
    mcp_ = std::move(mcp);
    model_ = std::move(model);
}

void ProcessGrokWorkerHost::start(const BatchTask& task) {
    Start asked{task.id, task.model, task.effort, task.prompt};
    if (!starts_.empty() || started_ >= kStartsPerPump) {
        starts_.push_back(std::move(asked));
        return;
    }
    ++started_;
    launch(asked);
}

void ProcessGrokWorkerHost::launch(const Start& task) {
    Worker w;
    w.session = std::make_unique<GrokWorkerSession>(room_, mcp_, served_tools_ ? served_tools_() : std::set<std::string>{},
                                                    task.model.empty() ? model_ : task.model, task.effort, task.prompt);
    const Status s = spawn_(w.proc);
    if (!s.is_ok() || !w.proc) {
        if (runner_) runner_->worker_failed(task.id, "the worker did not start: " + s.message());
        return;
    }
    const Status ws = w.proc->write_line(w.session->begin());
    workers_[task.id] = std::move(w);
    if (!ws.is_ok()) finish(task.id, {GrokWorkerSession::Event::Kind::Failed, "the worker's stdin: " + ws.message()});
}

void ProcessGrokWorkerHost::terminate(const std::string& task_id) {
    starts_.erase(std::remove_if(starts_.begin(), starts_.end(), [&](const Start& s) { return s.id == task_id; }), starts_.end());
    auto it = workers_.find(task_id);
    if (it == workers_.end()) return;
    if (auto line = it->second.session->cancel_line()) (void)it->second.proc->write_line(*line);
    (void)it->second.proc->terminate(false);
    ending_.push_back({std::move(it->second.proc), std::nullopt});
    workers_.erase(it);
}

void ProcessGrokWorkerHost::finish(const std::string& id, const GrokWorkerSession::Event& ev) {
    auto it = workers_.find(id);
    if (it != workers_.end()) {
        (void)it->second.proc->terminate(false);
        ending_.push_back({std::move(it->second.proc), std::nullopt});
        workers_.erase(it);
    }
    if (!runner_) return;
    if (ev.kind == GrokWorkerSession::Event::Kind::Finished) runner_->worker_finished(id, ev.text);
    else runner_->worker_failed(id, ev.text);
}

void ProcessGrokWorkerHost::pump(std::uint64_t now_ms) {
    const auto gone = std::remove_if(ending_.begin(), ending_.end(), [&](Ending& e) {
        std::vector<std::string> unread;
        bool eof = false;
        (void)e.proc->read_lines(0, unread, eof);  // a full pipe can keep it from ending
        if (e.proc->poll_exit().exited) return true;
        if (!e.since_ms || now_ms < *e.since_ms) e.since_ms = now_ms;
        if (now_ms - *e.since_ms < kEndGraceMs) return false;
        (void)e.proc->terminate(true);
        return true;
    });
    ending_.erase(gone, ending_.end());
    for (started_ = 0; started_ < kStartsPerPump && !starts_.empty();) {
        ++started_;
        const Start task = std::move(starts_.front());
        starts_.pop_front();
        launch(task);
    }
    std::vector<std::string> ids;
    for (auto at = workers_.upper_bound(read_after_); ids.size() < std::min(kReadsPerPump, workers_.size()); ++at) {
        if (at == workers_.end()) at = workers_.begin();
        ids.push_back(at->first);
    }
    for (const auto& id : ids) {
        read_after_ = id;
        auto it = workers_.find(id);
        if (it == workers_.end()) continue;  // ended by an earlier worker's end (a stop, a cancel)
        std::vector<std::string> lines;
        bool eof = false;
        const Status rs = it->second.proc->read_lines(0, lines, eof);
        {
            // A worker's stderr is drained by its handle (row 2.12) and taken here so it is not held. This host has no
            // redactor to log its words through, so the log says only how much it wrote: never its bytes.
            std::vector<std::string> err;
            std::vector<proto::OversizedLine> over;
            it->second.proc->take_stderr_lines(err, over);
            if (!err.empty() || !over.empty()) {
                std::size_t bytes = 0;
                std::size_t longest = 0;
                for (const auto& l : err) {
                    bytes += l.size();
                    longest = std::max(longest, l.size());
                }
                for (const auto& o : over) {
                    bytes += o.bytes;
                    longest = std::max(longest, o.bytes);
                }
                std::fprintf(stderr,
                             "nexus-driver: grok batch: worker %s wrote %zu stderr lines, %zu bytes, the longest "
                             "%zu bytes (not kept: no redactor here)\n",
                             id.c_str(), err.size() + over.size(), bytes, longest);
            }
        }
        std::optional<GrokWorkerSession::Event> end;
        for (const auto& line : lines) {
            std::vector<std::string> writes;
            const auto ev = it->second.session->feed(line, writes);
            for (const auto& w : writes) (void)it->second.proc->write_line(w);
            if (ev.kind == GrokWorkerSession::Event::Kind::Waiting) {
                if (runner_) runner_->worker_waiting(id, ev.text);
                it = workers_.find(id);
                if (it == workers_.end()) break;
            } else if (ev.kind != GrokWorkerSession::Event::Kind::None) {
                end = ev;
                break;
            }
        }
        if (!end && it != workers_.end() && (eof || !rs.is_ok())) end = it->second.session->eof();
        if (end) finish(id, *end);
    }
}

} // namespace nexus::app::drivers::grok_batch
