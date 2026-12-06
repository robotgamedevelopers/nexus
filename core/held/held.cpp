// nexus core, layer 5: held processes. held.h says what each call promises; CoreHeld.tla names each step.
#include "held/held.h"

#include <cstdio>

namespace nexus::core::held {

const char* const held_env_name = "NEXUS_CORE_HELD";

const char* state_name(State state) {
    switch (state) {
        case State::running: return "running";
        case State::exited: return "exited";
        case State::retired: return "retired";
        case State::lost: return "lost";
    }
    return "unknown";
}

namespace {

Status refuse(Code code, const std::string& what) { return Status{code, 0, what}; }
bool has_nul(const std::string& s) { return s.find('\0') != std::string::npos; }

std::string env_key(const std::string& entry) {
    std::size_t eq = entry.find('=');
    return eq == std::string::npos ? std::string() : entry.substr(0, eq);
}

bool is_held_key(const std::string& key) {
    static const char k[] = "NEXUS_CORE_HELD";
    if (key.size() != sizeof(k) - 1) return false;
    for (std::size_t i = 0; i < key.size(); ++i) {
        char c = key[i];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
        if (c != k[i]) return false;
    }
    return true;
}

Status build_environment(bool inherit, const std::vector<std::string>& overrides, const std::string& token,
                         std::vector<std::string>& out) {
    out.clear();
    if (inherit) {
        for (const std::string& e : platform::environment_entries()) {
            const std::string key = env_key(e);
            if (!key.empty() && !is_held_key(key)) out.push_back(e);
        }
    }
    for (const std::string& e : overrides) {
        std::size_t eq = e.find('=');
        if (has_nul(e) || eq == std::string::npos || eq == 0) {
            return refuse(Code::invalid, "spawn held: an environment entry is not NAME=value");
        }
        const std::string key = e.substr(0, eq);
        if (is_held_key(key)) continue;  // held children always carry core's authoritative token
        bool replaced = false;
        for (std::string& cur : out) {
            if (env_key(cur) == key && (replaced = true)) { cur = e; break; }
        }
        if (!replaced) out.push_back(e);
    }
    out.push_back(std::string(held_env_name) + "=" + token);
    return Status{};
}

}  // namespace

Manager::~Manager() { shutdown(); }

Manager::Entry* Manager::find(HeldId id) {
    for (Entry& e : entries_) if (e.record.id == id) return &e;
    return nullptr;
}

const Manager::Entry* Manager::find(HeldId id) const {
    for (const Entry& e : entries_) if (e.record.id == id) return &e;
    return nullptr;
}

Status Manager::lookup(const char* op, HeldId id, Entry*& out) {
    if ((out = find(id)) != nullptr) return Status{};
    return refuse(Code::not_found, std::string(op) + " held " + std::to_string(id) + ": not found");
}

HeldInfo Manager::info_of(const Entry& e) {
    HeldInfo info{e.record, e.lent_epoch, e.exit_delivered, {}};
    info.channels.reserve(e.channels.size());
    for (const Channel& c : e.channels) info.channels.push_back({c.target_fds, c.name});
    return info;
}

void Manager::notify(Step step, HeldId id, const Entry* e) const {
    if (observer_ == nullptr) return;
    if (e == nullptr) { observer_->seen(step, id, nullptr); return; }
    HeldInfo info = info_of(*e);
    observer_->seen(step, id, &info);
}

Status Manager::persist(Entry& e) {
    if (table_ == nullptr) {
        e.dirty = false;
        return Status{};
    }
    Status s = table_->upsert(e.record);
    e.dirty = !s.ok();
    return s;
}

std::string Manager::next_token(HeldId id) {
    ++token_seq_;
    std::uint64_t h = 14695981039346656037ull;
    for (std::uint64_t v : {core_epoch_, id, token_seq_}) {
        for (int b = 0; b < 8; ++b) h = (h ^ ((v >> (b * 8)) & 0xffu)) * 1099511628211ull;
    }
    char out[64];
    std::snprintf(out, sizeof out, "%llx-%llx-%016llx", static_cast<unsigned long long>(core_epoch_),
                  static_cast<unsigned long long>(id), static_cast<unsigned long long>(h));
    return out;
}

Status Manager::open(HeldTable* table, Observer* observer) {
    Status s = shutdown();
    if (!s.ok()) return s;
    entries_.clear();
    table_ = table;
    observer_ = observer;
    app_epoch_ = 0;
    app_connected_ = false;
    token_seq_ = 0;
    if (table_ == nullptr) {
        core_epoch_ = 1;
        next_id_ = 1;
        notify(Step::open, 0, nullptr);
        return Status{};
    }
    HeldSnapshot snap;
    if (!(s = table_->load(snap)).ok()) return s;
    core_epoch_ = snap.last_core_epoch + 1;
    HeldId max_id = 0;
    for (const HeldRecord& r : snap.records) {
        if (r.id == 0) return refuse(Code::invalid, "held open: persisted record id 0 is invalid");
        if (r.id > max_id) max_id = r.id;
    }
    next_id_ = snap.next_id > max_id ? snap.next_id : max_id + 1;
    if (next_id_ == 0) next_id_ = 1;
    if (!(s = table_->save_meta(next_id_, core_epoch_)).ok()) return s;
    for (const HeldRecord& r : snap.records) {
        Entry e;
        e.record = r;
        e.from_prior_core = true;
        entries_.push_back(std::move(e));
    }
    notify(Step::open, 0, nullptr);
    for (Entry& e : entries_) {
        if (e.record.state == State::running) {
            // A running row from a prior core incarnation cannot be safely re-attached by raw PID.
            e.record.state = State::lost;
            e.record.has_exit_status = false;
            e.dirty = true;
            if (!(s = persist(e)).ok()) return s;
            notify(Step::reconcile, e.record.id, &e);
        }
    }
    return Status{};
}

Status Manager::shutdown() {
    Status first_err;
    for (Entry& e : entries_) {
        if (e.record.state == State::running && e.process.running()) {
            ExitStatus st;
            Status ks = e.process.kill_group();
            Status ws = e.process.wait(st);
            if (!ws.ok() && first_err.ok()) first_err = !ks.ok() ? ks : ws;
            e.record.state = State::exited;
            e.record.has_exit_status = ws.ok();
            if (ws.ok()) e.record.exit_status = st;
            e.dirty = true;
            Status ps = persist(e);
            if (!ps.ok() && first_err.ok()) first_err = ps;
        } else if (e.dirty) {
            Status ps = persist(e);
            if (!ps.ok() && first_err.ok()) first_err = ps;
        }
        e.channels.clear();
        e.lent_epoch = 0;
        e.exit_delivered = false;
    }
    app_connected_ = false;
    return first_err;
}

Status Manager::begin_app(Epoch& out_app_epoch) {
    app_connected_ = true;
    out_app_epoch = ++app_epoch_;
    for (Entry& e : entries_) { e.lent_epoch = 0; e.exit_delivered = false; }
    notify(Step::app_begin, out_app_epoch, nullptr);
    return Status{};
}

Status Manager::disconnect_app() {
    if (!app_connected_) return refuse(Code::closed, "disconnect_app: no active application epoch");
    app_connected_ = false;
    for (Entry& e : entries_) { e.lent_epoch = 0; e.exit_delivered = false; }
    notify(Step::app_disconnect, app_epoch_, nullptr);
    return Status{};
}

Status Manager::spawn(SpawnRequest& request, HeldInfo& out) {
    auto cleanup = [&]() {
        for (ChannelSpec& c : request.channels) { c.held_handle.reset(); c.child_handle.reset(); }
    };
    if (!app_connected_) { cleanup(); return refuse(Code::closed, "spawn held: no active application server"); }
    if (request.argv.empty() || request.argv[0].empty()) { cleanup(); return refuse(Code::invalid, "spawn held: no program"); }

    std::vector<int> seen_fds;
    for (const ChannelSpec& c : request.channels) {
        if (c.target_fds.empty() || c.held_handle.valid() != c.child_handle.valid()) {
            cleanup();
            return refuse(Code::invalid, "spawn held: invalid channel specification");
        }
        for (int fd : c.target_fds) {
            if (fd < 0) { cleanup(); return refuse(Code::invalid, "spawn held: negative descriptor"); }
            for (int p : seen_fds) if (p == fd) { cleanup(); return refuse(Code::invalid, "spawn held: duplicate descriptor"); }
            seen_fds.push_back(fd);
        }
    }

    const HeldId id = next_id_++;
    if (table_ != nullptr) {
        Status s = table_->save_meta(next_id_, core_epoch_);
        if (!s.ok()) { cleanup(); return s; }
    }
    const std::string token = next_token(id);

    platform::SpawnOptions opts{request.argv, false, {}, request.directory, {}};
    Status s = build_environment(request.inherit_environment, request.environment, token, opts.environment);
    if (!s.ok()) { cleanup(); return s; }

    std::vector<Channel> core_channels;
    std::vector<Handle> child_ends;
    for (ChannelSpec& spec : request.channels) {
        Handle held_end, child_end;
        if (spec.held_handle.valid()) {
            held_end = std::move(spec.held_handle);
            child_end = std::move(spec.child_handle);
        } else if (!(s = platform::local_pair(held_end, child_end)).ok()) {
            cleanup();
            return s;
        }
        for (int fd : spec.target_fds) opts.handles.push_back({fd, child_end.get()});
        core_channels.push_back({spec.target_fds, spec.name, std::move(held_end)});
        child_ends.push_back(std::move(child_end));
    }

    platform::Process process;
    s = platform::Process::spawn(opts, process);
    child_ends.clear();  // Close every child-side copy in core immediately after spawn.
    if (!s.ok()) return s;

    Entry entry;
    entry.record = {id, core_epoch_, token, process.pid(), request.kind, request.argv, State::running, false, {}};
    entry.channels = std::move(core_channels);
    entry.process = std::move(process);
    if (!(s = persist(entry)).ok()) {
        entry.process.kill_group();
        ExitStatus ignored;
        entry.process.wait(ignored);
        entry.channels.clear();
        return s;
    }
    entries_.push_back(std::move(entry));
    out = info_of(entries_.back());
    notify(Step::spawn, id, &entries_.back());
    return Status{};
}

Status Manager::poll_entry(Entry& e) {
    if (e.record.state == State::running) {
        bool ended = false;
        ExitStatus st;
        Status s = e.process.poll(ended, st);
        if (!s.ok() || !ended) return s;
        e.record.state = State::exited;
        e.record.has_exit_status = true;
        e.record.exit_status = st;
        e.dirty = true;
    }
    if (e.dirty) return persist(e);
    return Status{};
}

Status Manager::poll(HeldId id, HeldInfo& out) {
    Entry* e = nullptr;
    Status s = lookup("poll", id, e);
    if (!s.ok()) return s;
    if (e->record.state == State::retired || e->record.state == State::lost) {
        return refuse(Code::closed, "poll held " + std::to_string(id) + ": " + state_name(e->record.state));
    }
    if (e->record.state == State::running || e->dirty) {
        if (!(s = poll_entry(*e)).ok()) return s;
        notify(e->record.state == State::exited ? Step::poll_exited : Step::poll_alive, id, e);
    }
    out = info_of(*e);
    return Status{};
}

Status Manager::poll_all() {
    for (Entry& e : entries_) {
        if (e.record.state != State::running && !e.dirty) continue;
        Status s = poll_entry(e);
        if (!s.ok()) return s;
        notify(e.record.state == State::exited ? Step::poll_exited : Step::poll_alive, e.record.id, &e);
    }
    return Status{};
}

Status Manager::adopt(const AdoptRequest& req, HeldInfo& out) {
    if (!app_connected_) return refuse(Code::closed, "adopt held: no active application server");
    Entry* e = find(req.id);
    if (e == nullptr) { notify(Step::adopt_refused, req.id, nullptr); return refuse(Code::not_found, "adopt held: not found"); }
    if (e->record.state == State::lost || e->record.state == State::retired || e->from_prior_core ||
        e->record.core_epoch != core_epoch_) {
        notify(Step::adopt_refused, req.id, e);
        return refuse(Code::closed, "adopt held: stale or finalized held record");
    }
    if (req.token.empty() || req.token != e->record.token) {
        notify(Step::adopt_refused, req.id, e);
        return refuse(Code::invalid, "adopt held: identity token mismatch");
    }
    if (req.expected_pid > 0 && req.expected_pid != e->record.pid) {
        notify(Step::adopt_refused, req.id, e);
        return refuse(Code::invalid, "adopt held: process id mismatch");
    }
    Status s = poll_entry(*e);
    if (!s.ok()) return s;
    out = info_of(*e);
    notify(Step::adopt_ok, req.id, e);
    return Status{};
}

Status Manager::reclaim(HeldId id) {
    if (!app_connected_) return refuse(Code::closed, "reclaim held: no active application server");
    Entry* e = nullptr;
    Status s = lookup("reclaim", id, e);
    if (!s.ok()) return s;
    if (e->record.state == State::retired || e->record.state == State::lost || e->lent_epoch != app_epoch_) {
        return refuse(Code::closed, "reclaim held: not lent to active application epoch");
    }
    e->lent_epoch = 0;
    e->exit_delivered = false;
    notify(Step::reclaim, id, e);
    return Status{};
}

Status Manager::lend(HeldId id, const Handle& connection, LendResult& out) {
    out = LendResult{};
    if (!app_connected_) return refuse(Code::closed, "lend held: no active application server");
    if (!connection.valid()) return refuse(Code::invalid, "lend held: invalid connection handle");
    Entry* e = nullptr;
    Status s = lookup("lend", id, e);
    if (!s.ok()) return s;
    out.info = info_of(*e);
    if (e->record.state == State::retired || e->record.state == State::lost || e->from_prior_core) {
        notify(Step::lend_refused, id, e);
        return refuse(Code::closed, "lend held: no descriptors available");
    }
    if (e->lent_epoch == app_epoch_) {
        notify(Step::lend_refused, id, e);
        return refuse(Code::busy, "lend held: already lent to active application epoch");
    }
    // Always poll before lending so a dead child surfaces its ExitStatus atomically.
    if (!(s = poll_entry(*e)).ok()) return s;
    for (const Channel& ch : e->channels) {
        if (!(s = platform::send_handle(connection, ch.handle.get())).ok()) return s;
    }
    e->lent_epoch = app_epoch_;
    e->exit_delivered = (e->record.state == State::exited);
    out.info = info_of(*e);
    out.handles_sent = e->channels.size();
    out.exit_delivered = e->exit_delivered;
    notify(Step::lend, id, e);
    return Status{};
}

Status Manager::stop(HeldId id, ExitStatus& out) {
    Entry* e = nullptr;
    Status s = lookup("stop", id, e);
    if (!s.ok()) return s;
    if (e->record.state != State::running) {
        if (e->record.has_exit_status) out = e->record.exit_status;
        notify(Step::stop_refused, id, e);
        return refuse(Code::closed, "stop held: already " + std::string(state_name(e->record.state)));
    }
    Status ks = e->process.kill_group();
    ExitStatus st;
    Status ws = e->process.wait(st);
    if (!ws.ok()) return !ks.ok() ? ks : ws;
    e->record.state = State::exited;
    e->record.has_exit_status = true;
    e->record.exit_status = st;
    e->dirty = true;
    out = st;
    Status ps = persist(*e);
    notify(Step::stop, id, e);
    return ps;
}

Status Manager::retire(HeldId id) {
    Entry* e = nullptr;
    Status s = lookup("retire", id, e);
    if (!s.ok()) return s;
    if (e->record.state == State::running) return refuse(Code::busy, "retire held: child still running");
    if (e->record.state == State::retired) return refuse(Code::closed, "retire held: already retired");
    e->channels.clear();
    e->lent_epoch = 0;
    e->exit_delivered = false;
    e->record.state = State::retired;
    s = table_ != nullptr ? table_->remove(id) : Status{};
    if (s.ok()) e->dirty = false;
    notify(Step::retire, id, e);
    return s;
}

Status Manager::get(HeldId id, HeldInfo& out) const {
    const Entry* e = find(id);
    if (e == nullptr) return refuse(Code::not_found, "held " + std::to_string(id) + ": not found");
    out = info_of(*e);
    return Status{};
}

std::vector<HeldInfo> Manager::list() const {
    std::vector<HeldInfo> out;
    out.reserve(entries_.size());
    for (const Entry& e : entries_) out.push_back(info_of(e));
    return out;
}

Status check_install_origin(const std::string& marker, std::int64_t caller_pgid, const HeldSnapshot* snapshot,
                            bool core_live) {
    if (!marker.empty()) {
        return refuse(Code::invalid, std::string(held_env_name) + " is set: core install refused inside held child");
    }
    if (core_live && snapshot != nullptr && caller_pgid > 0) {
        for (const HeldRecord& rec : snapshot->records) {
            if (rec.core_epoch == snapshot->last_core_epoch && rec.state == State::running && rec.pid == caller_pgid) {
                return refuse(Code::invalid, "process group matches live held nexus child: core install refused");
            }
        }
    }
    return Status{};
}

Status install(const std::string& root, const std::string& executable, std::string& id, HeldTable* table,
               boot::Observer* boot_observer, Observer* held_observer) {
    std::string marker;
    platform::environment_value(held_env_name, marker);
    HeldSnapshot snap;
    bool has_snap = false, core_live = false;
    if (table != nullptr) {
        platform::Lock lock;
        Status ls = platform::Lock::try_acquire(root + "/boot.lock", lock);
        core_live = (!ls.ok() && ls.code == Code::busy);
        if (core_live && table->load(snap).ok()) has_snap = true;
    }
    Status origin = check_install_origin(marker, platform::process_group_id(), has_snap ? &snap : nullptr, core_live);
    if (!origin.ok()) {
        if (held_observer != nullptr) held_observer->seen(Step::install_refused, 0, nullptr);
        return origin;
    }
    if (held_observer != nullptr) held_observer->seen(Step::install_allowed, 0, nullptr);
    return boot::install(root, executable, id, boot_observer);
}

}  // namespace nexus::core::held
