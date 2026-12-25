// The server's half of keeping each vendor CLI up to date (vendor_update_service.h).

#include "vendor_update_service.h"

#include <utility>

namespace nexus::app::drivers::vendor_update {

namespace {

Note named(std::string kind, std::map<std::string, std::string> fields = {}) {
    Note n;
    n.kind = std::move(kind);
    n.fields = std::move(fields);
    return n;
}

} // namespace

// What one job did, written by its work (off the loop) and read by its done (on the loop, after the work ended).
struct Service::Job {
    std::string harness;
    std::string program;
    StepKind kind = StepKind::Look;
    bool probe = false;
    bool ok = false;           // the work ran to its end
    bool on_loop = false;      // the work found itself on the loop and did nothing
    Probe found;
    CheckResult checked;
    Result result;
};

Service::Service(Hooks hooks, std::string keep_dir, std::string server_dir, Engine engine)
    : hooks_(std::move(hooks)), keep_dir_(std::move(keep_dir)), server_dir_(std::move(server_dir)),
      engine_(std::move(engine)) {}

// The table's updater, or nexus's own fetch for a program it placed itself (v1's ownCopy).
Updater Service::updater_for(const std::string& harness, const Probe& p) const {
    const Updater& u = *engine_.updater(harness);
    return server_dir_.empty() || p.real.empty() ? u : own_copy(u, p.real, server_dir_);
}

bool Service::open(Note* why) {
    loop_ = std::this_thread::get_id();
    std::string text;
    bool present = false;
    Note n;
    if (!hooks_.load || !hooks_.load(&text, &present, &n)) {
        broken_ = true;
        if (why != nullptr) *why = named("book-unreadable").with_why(n);
        return false;
    }
    if (present) {
        Engine read = engine_;
        if (!read.read(text, &n)) {
            broken_ = true;
            if (why != nullptr) *why = named("book-unreadable").with_why(n);
            return false;
        }
        engine_ = std::move(read);
    }
    broken_ = false;
    said_broken_ = false;
    opened_ = true;
    return true;
}

void Service::say(const std::string& harness, const Note& n) const {
    if (hooks_.log && !n.empty()) hooks_.log(harness, n);
}

bool Service::save_book(const std::string& harness) {
    Note why;
    if (hooks_.save && hooks_.save(engine_.text(), &why)) return true;
    say(harness, named("book-not-saved").with_why(why));
    return false;
}

Ports Service::narrowed(Ports p, const std::string& program, std::thread::id loop) {
    auto run = std::move(p.run);
    p.run = [run, program, loop](const std::vector<std::string>& argv, int seconds) {
        Run r;
        if (std::this_thread::get_id() == loop) {
            r.end = Run::End::NotStarted;
            r.err = "on the engine's loop";
            return r;
        }
        if (argv.empty() || (argv.front() != "/usr/bin/curl" && argv.front() != program) || !run) {
            r.end = Run::End::NotStarted;
            r.err = "not a program a step may run";
            return r;
        }
        return run(argv, seconds);
    };
    auto canary = std::move(p.canary);
    p.canary = [canary, loop](const std::string& harness, std::vector<Ready>* ais, Note* why) {
        if (std::this_thread::get_id() == loop || !canary) {
            if (why != nullptr) *why = named("on-loop");
            return false;
        }
        return canary(harness, ais, why);
    };
    return p;
}

void Service::tick(std::uint64_t now, const std::vector<InUse>& in_use, const Policy& policy,
                   const std::set<std::string>& requested) {
    if (broken_) {
        if (!said_broken_) say("", named("book-unreadable"));
        said_broken_ = true;
        return;
    }
    if (!opened_ || running_) return;
    for (const InUse& u : in_use) {
        if (u.program.empty() || engine_.updater(u.harness) == nullptr) continue;
        const auto pit = probes_.find(u.harness);
        if (pit == probes_.end() || pit->second.program != u.program) {
            submit_probe(u);
            return;
        }
        const Probe& p = pit->second;
        say(u.harness, engine_.use(u.harness, u.program, p.linked, updater_for(u.harness, p).places));
        const Book* b = engine_.book(u.harness);
        if (b == nullptr) continue;
        if (b->phase == Phase::Waiting && !p.version.empty() && p.version != b->installed) {
            // Another version since the probe (other hands): the copy's place and the pin are read again first.
            submit_probe(u);
            return;
        }
        const Phase was = b->phase;
        const auto step = engine_.next(u.harness, now, policy, u.quiet, requested.count(u.harness) != 0);
        if (!step) {
            if (engine_.book(u.harness)->phase != was) (void)save_book(u.harness);
            continue;
        }
        submit_step(u, *step, now);
        return;   // one step at a time
    }
}

void Service::submit_probe(const InUse& u) {
    auto job = std::make_shared<Job>();
    job->harness = u.harness;
    job->program = u.program;
    job->probe = true;
    const std::string keep = keep_dir_ + "/" + u.harness;
    const std::thread::id loop = loop_;
    auto ports_of = hooks_.ports;
    const std::vector<std::string> ais = u.ais;
    const Book* now_book = engine_.book(u.harness);
    const std::optional<Book> book = now_book != nullptr ? std::optional<Book>(*now_book) : std::nullopt;
    const Updater table = *engine_.updater(u.harness);
    auto work = [job, keep, loop, ports_of, ais, book, table]() {
        if (std::this_thread::get_id() == loop) {
            job->on_loop = true;
            return;
        }
        Ports ports = narrowed(ports_of(job->harness, job->program, ais), job->program, loop);
        Note why;
        job->found.program = job->program;
        job->found.version = installed_version(job->program, ports, &why);
        job->found.real = ports.real ? ports.real(job->program) : std::string();
        const std::vector<Link> chain = ports.chain ? ports.chain(job->program) : std::vector<Link>{};
        job->found.linked = through_own_dir(table, chain);
        job->found.behind_link = !chain.empty();
        if (!job->found.version.empty()) job->found.kept = kept_paths(job->program, job->found.version, keep, ports);
        if (book && book->interrupted && !book->stranded && book->program == job->program) {
            job->found.pin = pin_for(*book, keep, ports);
        }
        job->ok = true;
    };
    auto done = [this, job]() {
        running_ = false;
        // A probe that did not finish leaves no probe: the next tick asks again (nothing else waits on it).
        if (job->ok) probes_[job->harness] = job->found;
    };
    Note why;
    running_ = true;
    if (!hooks_.submit || !hooks_.submit(u.harness, work, done, &why)) {
        running_ = false;
        say(u.harness, named("job-not-submitted").with_why(why));
    }
}

void Service::submit_step(const InUse& u, const Step& s, std::uint64_t now) {
    const std::string h = u.harness;
    const Probe p = probes_[h];
    const Updater up = updater_for(h, p);
    Book* b = engine_.book(h);
    const bool changes = s.kind == StepKind::Update || s.kind == StepKind::Recover;
    if (s.kind == StepKind::Update) {
        if (p.version == b->from) engine_.begin_step(h, p.kept);
        // Beside, through its updater's own directory, or nexus's own copy behind a link: starts run the file the program
        // resolved to, which the install never writes. Else (in place, a link of another installer's, or nexus's own
        // copy that is itself the file, made a link to the version placed) they are held until the step ends.
        if (up.beside && (up.places ? p.behind_link : p.linked) && !p.real.empty() && p.real != u.program) pinned_[h] = p.real;
        else held_.insert(h);
    } else if (s.kind == StepKind::Recover) {
        if (!p.pin.empty()) pinned_[h] = p.pin;
        else held_.insert(h);
    }
    const std::string from = b->from;
    auto fail = [this, h, from, changes, now, s](const Note& why) {
        if (s.kind == StepKind::Recover) {
            // The way back never ran: the book stays read back in the middle of the step (the machine may hold the
            // version tried), and goes back at the next safe moment.
            go_back_later(h, why);
            return;
        }
        if (changes) {
            Result r;
            r.end = Result::End::Failed;
            r.from = from;
            r.why = why;
            say(h, engine_.updated(h, now, r));
        } else {
            say(h, engine_.checked(h, now, CheckResult{false, {}, {}, why}));
        }
        pinned_.erase(h);
        held_.erase(h);
        (void)save_book(h);
    };
    // The book says the step began before the step does: a stop from here on is read back as one.
    if (!save_book(h)) {
        fail(named("book-not-saved"));
        return;
    }
    auto job = std::make_shared<Job>();
    job->harness = h;
    job->program = u.program;
    job->kind = s.kind;
    const std::string target = s.target;
    const std::string keep = keep_dir_ + "/" + h;
    const std::set<std::string> refused = b->refused;
    const std::string kept_unit = b->kept_unit;
    const std::string kept_was = b->kept_was;
    const std::vector<Link> before_chain = b->before_chain;
    const std::string before_real = b->before_real;
    const bool turns_running = !u.quiet;
    const std::thread::id loop = loop_;
    auto ports_of = hooks_.ports;
    const std::vector<std::string> ais = u.ais;
    auto work = [job, up, target, keep, refused, kept_unit, kept_was, before_chain, before_real,
                 turns_running, loop, ports_of, ais]() {
        if (std::this_thread::get_id() == loop) {
            job->on_loop = true;
            return;
        }
        Ports ports = narrowed(ports_of(job->harness, job->program, ais), job->program, loop);
        switch (job->kind) {
            case StepKind::Look: job->checked = look(job->program, ports); break;
            case StepKind::Check: job->checked = check(up, job->program, ports); break;
            case StepKind::Update: job->result = update(up, job->program, target, keep, refused, ports, turns_running); break;
            case StepKind::Recover:
                job->result = recover(job->program, target, kept_unit, keep, ports, before_chain, before_real, kept_was);
                break;
        }
        job->ok = true;
    };
    auto done = [this, job, now, changes, from]() {
        running_ = false;
        const std::string& h = job->harness;
        if (!job->ok) {
            const Note why = named(job->on_loop ? "on-loop" : "step-did-not-finish");
            // A way back that did not finish, or an update that ended part way (it may have installed; one asked to
            // run on the loop ran nothing): read back as after a stop in the middle of it (VendorUpdateService.tla
            // StartsOnGood, SavedBeforeJob; the fault abortlifts is what this did before).
            if (job->kind == StepKind::Recover || (job->kind == StepKind::Update && !job->on_loop)) {
                go_back_later(h, why);
                return;
            }
            if (changes) {
                Result r;
                r.end = Result::End::Failed;
                r.from = from;
                r.why = why;
                say(h, engine_.updated(h, now, r));
            } else {
                say(h, engine_.checked(h, now, CheckResult{false, {}, {}, why}));
            }
        } else if (changes) {
            say(h, engine_.updated(h, now, job->result));
        } else {
            say(h, engine_.checked(h, now, job->checked));
            if (job->checked.ok) checked_.insert(h);
        }
        pinned_.erase(h);
        held_.erase(h);
        if (changes) probes_.erase(h);   // what an update or a way back changed is read again before the next
        (void)save_book(h);
    };
    Note why;
    running_ = true;
    if (!hooks_.submit || !hooks_.submit(h, work, done, &why)) {
        running_ = false;
        fail(named("job-not-submitted").with_why(why));
    }
}

void Service::go_back_later(const std::string& h, const Note& why) {
    // As Engine::read() leaves a book read back in the middle of a step: its version before, the copy it names (the
    // Book is the engine's; this is the one change of it made here, the one read() makes at a start).
    if (Book* b = engine_.book(h)) {
        b->phase = Phase::Idle;
        b->interrupted = true;
        b->stranded = false;
        say(h, named("will-go-back", {{"from", b->from}}).with_why(why));
    }
    pinned_.erase(h);
    held_.erase(h);
    probes_.erase(h);   // the next probe reads the copy a start runs meanwhile (pin_for); held until then
    (void)save_book(h);
}

StartGate Service::start(const std::string& harness, const std::string& binary) const {
    StartGate g;
    g.program = binary;
    if (broken_) return g;
    const Book* b = engine_.book(harness);
    if (b == nullptr || b->program != binary) return g;
    if (held_.count(harness) != 0) {
        g.program.clear();
        g.held = named("start-held-updating", {{"harness", harness}});
        return g;
    }
    if (const auto it = pinned_.find(harness); it != pinned_.end()) {
        g.program = it->second;
        return g;
    }
    if (b->interrupted && !b->stranded) {
        // Read back in the middle of a step, not yet gone back: the copy of the version before (found whole by the
        // probe, pin_for), or nothing.
        const auto p = probes_.find(harness);
        if (p != probes_.end() && p->second.program == binary && !p->second.pin.empty()) {
            g.program = p->second.pin;
        } else {
            g.program.clear();
            g.held = named("start-held-going-back", {{"harness", harness}, {"from", b->from}});
        }
    }
    return g;
}

} // namespace nexus::app::drivers::vendor_update
