// nexus_bus_status start and restart: an AI with fleet admin mends another AI (v1.0.80 Drivers::adminStart, adminRestart
// and serveRestarts, src/server/drivers.cpp:2954-3176). The tool has judged who asks and that the AI is here with a session
// (app/broker/bus_mcp.cpp, bus_query_impl.inl). The answer says what is so now; the act itself is the next pass's, as in
// v1: the call stands in a pass over the seats' own connections, and a restart closes some of them. What a start and a
// restart do to a driver is app/drivers/admin_mend.cpp's.
#include "app/engine/engine.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace nexus::app::engine {

std::vector<std::string> UnifiedServerEngine::open_sessions_of(const std::string& name) const {
    std::vector<std::string> out;
    const std::string want = bus::ascii_lower(name);
    for (const std::string& sid : drivers_ ? drivers_->session_ids() : std::vector<std::string>{}) {
        const auto* snap = drivers_->session(sid);
        if (snap != nullptr && !snap->closed && bus::ascii_lower(snap->config.ai_name) == want && drivers_->tab_is_open(sid)) {
            out.push_back(sid);
        }
    }
    return out;
}

broker::DutyAnswer UnifiedServerEngine::ask_admin_start(const std::string& by, const std::string& name) {
    std::string answer;
    bool any = false;
    for (const std::string& sid : open_sessions_of(name)) {
        bool starts = false;
        const std::string line = drivers_->admin_start_says(sid, starts);
        answer += (answer.empty() ? "" : "\n") + ("session " + sid + ": " + line);
        std::fprintf(stderr, "nexus-server: %s asked nexus to start %s's driver again: %s\n", by.c_str(), name.c_str(),
                     line.c_str());
        any = any || starts;
    }
    if (answer.empty()) {
        return {false, name + " has no session on this server: nothing to start. Its first prompt or message starts one."};
    }
    if (any) admin_asks_.push_back({false, by, name});
    return {true, answer};
}

broker::DutyAnswer UnifiedServerEngine::ask_admin_restart(const std::string& by, const std::string& name) {
    const std::string ai = bus::ascii_lower(name);
    if (std::any_of(admin_asks_.begin(), admin_asks_.end(),
                    [&](const AdminAsk& a) { return a.restart && bus::ascii_lower(a.name) == ai; })) {
        return {true, name + "'s restart is already asked for; it runs within the second."};
    }
    std::string answer;
    for (const std::string& sid : open_sessions_of(name)) {
        answer += (answer.empty() ? "" : "\n") + ("session " + sid + ": " + drivers_->admin_restart_ends(sid) + ".");
    }
    if (answer.empty()) {
        return {false, name + " has no session on this server: nothing to restart. Its first prompt or message starts one."};
    }
    const bool stopped = bus_->stopped(ai) || bus_->awaiting_person(ai);
    admin_asks_.push_back({true, by, name});
    std::fprintf(stderr, "nexus-server: %s asked nexus to restart %s (nexus_bus_status restart)\n", by.c_str(), name.c_str());
    return {true, "Restarting " + name + " as the person's stop does (the blank slate: every turn, child agent and background "
                  "program of it stopped, its queued prompts, self-wakes and declarations dropped, messages from other AIs kept), its "
                  "harness then started afresh on the same conversation for what waits." +
                  (stopped ? " The person had stopped " + name + ", so it stays stopped until the person prompts it."
                           : " Its stop ends with the restart, so what other AIs sent it goes on.") +
                  " It is told who restarted it and what was ended, in its notice of ended work.\n" + answer};
}

void UnifiedServerEngine::serve_admin_asks(std::uint64_t now_ms) {
    for (const AdminAsk& ask : std::exchange(admin_asks_, {})) {
        const std::vector<std::string> sids = open_sessions_of(ask.name);
        if (sids.empty()) continue;  // its sessions closed since the ask
        if (!ask.restart) {
            for (const std::string& sid : sids) {
                if (const auto st = drivers_->start_by_admin(sid, ask.by, now_ms); !st.is_ok()) {
                    std::fprintf(stderr, "nexus-server: the start %s asked for of session %s failed: %s\n", ask.by.c_str(),
                                 sid.c_str(), st.message().c_str());
                }
            }
            continue;
        }
        const std::string name = drivers_->session(sids.front())->config.ai_name;
        const std::string ai = bus::ascii_lower(name);
        std::string ended;
        for (const std::string& sid : sids) {
            ended += (ended.empty() ? "" : "; ") + ("session " + sid + ": " + drivers_->admin_restart_ends(sid));
        }
        const bool stays_stopped = bus_->stopped(ai) || bus_->awaiting_person(ai);
        // The person's stop, by the parts /stop takes. One the bus cannot record is no restart: nothing of it is begun.
        if (const auto stop = bus_->stop_by_person(ai); !stop.ok) {
            std::fprintf(stderr, "nexus-server: %s's restart of %s was refused: %s\n", ask.by.c_str(), name.c_str(),
                         stop.message.c_str());
            continue;
        }
        if (cursor_ && !cursor_->blank_slate(name).is_ok()) {
            std::fprintf(stderr, "nexus engine: could not clear the cursor of %s\n", name.c_str());
        }
        stop_ai_async_jobs(ai);
        // Its declarations, every one, as its own release would (v1 Hub::blankSlate, src/sync/hub.cpp:6041-6050).
        auto& ledger = broker_->ledger();
        for (const auto& item : ledger.list(name)) {
            if (std::string why; !ledger.release(name, item.id, why)) {
                std::fprintf(stderr, "nexus-server: a declaration of %s was not dropped: %s\n", name.c_str(), why.c_str());
            }
        }
        const auto done = drivers_->restart_by_admin(
            name, ask.by + " restarted you (nexus_bus_status restart) at " + bus::utc_minute(now_ms) +
                      ", as the person's stop does: " + ended + ".", stays_stopped, now_ms);
        if (!done.is_ok()) {
            std::fprintf(stderr, "nexus-server: %s's restart of %s: %s\n", ask.by.c_str(), name.c_str(), done.message().c_str());
        }
        if (stays_stopped || !done.is_ok()) {
            std::fprintf(stderr, "nexus-server: %s restarted %s (nexus_bus_status restart): the blank slate, then left stopped%s\n",
                         ask.by.c_str(), name.c_str(), stays_stopped ? ", as the person had stopped it" : "");
            continue;
        }
        resume_ai_async_jobs(ai);
        if (const auto lifted = bus_->prompted_by_person(ai); !lifted.ok) {
            std::fprintf(stderr, "nexus engine: could not release held mail for %s: %s\n", ai.c_str(), lifted.message.c_str());
        }
        if (cursor_ && !cursor_->prompted_by_person(name).is_ok()) {
            std::fprintf(stderr, "nexus engine: could not end the cursor stop for %s\n", name.c_str());
        }
        std::fprintf(stderr, "nexus-server: %s restarted %s (nexus_bus_status restart): the blank slate, then its stop ended, so "
                     "what waits goes to a fresh driver\n", ask.by.c_str(), name.c_str());
    }
}

}  // namespace nexus::app::engine
