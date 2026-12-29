// A session manager over one in-memory store that a server's end and the next server's start can be played on, and a
// process host that refuses starts when told to. Shared by owed_work_test.cpp and owed_work_walk.cpp.
#pragma once

#include "json.h"
#include "sessions.h"

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::drivers::test {

class RefusingHost final : public ProcessHost {
public:
    explicit RefusingHost(MockProcessHost& inner) : inner_(inner) {}
    bool refuse = false;
    bool missing = false;   // something the start needs is not there: the answer is a refusal, not a failure
    int tries = 0;
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        ++tries;
        if (missing) return Status::refused("something is missing");
        return refuse ? Status::failed("spawn refused") : inner_.spawn(spec, fds, out);
    }
    Status adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) override {
        return inner_.adopt(state, out);
    }

private:
    MockProcessHost& inner_;
};

struct ServerRig {
    struct FixtureFs : store::MemFs {
        bool refuse_next_commit = false;
        store::Status ready_to_commit() override {
            if (std::exchange(refuse_next_commit, false)) return store::Status::refused("no spare descriptors");
            return store::Status::ok();
        }
    } mem;
    std::unique_ptr<store::Store> store;
    std::vector<std::string> written;
    MockProcessHost host;
    RefusingHost refusing{host};
    DriverFaultToggles faults;
    std::unique_ptr<DriverSessionManager> mgr;
    bool ok = false;

    explicit ServerRig(Harness h, DriverFaultToggles f = {}) : faults(f) {
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        if (!store::Store::open(mem, "owed-work", store::OpenOptions{}, store).is_ok() || !start_server(1000)) return;
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada";
        cfg.harness = h;
        cfg.account = "acct";
        cfg.binary = "/bin/driver";
        if (h != Harness::Mock) cfg.account_home = (std::filesystem::current_path() / "owed-work-home").string();
        cfg.include_project_tools = false;
        ok = mgr->create_or_update_session(cfg).is_ok();
    }
    bool start_server(std::uint64_t now_ms) {
        mgr.reset();
        if (!DriverSessionManager::open(*store, refusing, "srv1", "/srv", mgr, faults, now_ms).is_ok()) return false;
        mgr->set_admin_authority([](const std::string&) { return true; });
        return true;
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    bool say(const proto::DriverMessage& m, std::uint64_t now_ms) {
        host.enqueue_stdout_all(proto::encode_driver_message(m));
        return mgr->poll_session("s", 0, now_ms).is_ok();
    }
    std::size_t count(const char* needle) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.find(needle) != std::string::npos ? 1 : 0;
        return n;
    }
};

}  // namespace nexus::app::drivers::test
