#pragma once

// A fake process host for the upgrade drain's walk and unit test (swap row 3.10): one fake driver per session ("s1",
// "s2"), found by the session's directory in the launch's cwd. The test decides what each driver writes, and when it
// exits; no OS process runs.

#include "sessions.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers::test {

// One fake driver per session, found by the session's directory in the launch's cwd.
class SeatHost final : public ProcessHost {
public:
    class Handle final : public ProcessHandle {
    public:
        Handle(SeatHost& host, std::string seat, std::int64_t pid) : host_(host), seat_(std::move(seat)), pid_(pid) {}
        ~Handle() override {
            auto it = host_.handles_.find(seat_);
            if (it != host_.handles_.end() && it->second == this) host_.handles_.erase(it);
        }
        Status write_line(std::string_view line) override {
            if (exited) return Status::failed("fake driver exited");
            written.emplace_back(line);
            return Status::ok();
        }
        Status close_stdin() override {
            input_closed = true;
            return Status::ok();
        }
        Status read_lines(int, std::vector<std::string>& out, bool& eof) override {
            out.assign(lines.begin(), lines.end());
            lines.clear();
            eof = exited;
            return Status::ok();
        }
        ProcessExit poll_exit() override { return ProcessExit{exited, exited ? std::optional<int>(0) : std::nullopt, {}}; }
        Status terminate(bool) override {
            exited = true;
            return Status::ok();
        }
        std::int64_t pid() const override { return pid_; }
        std::deque<std::string> lines;
        std::vector<std::string> written;  // every line nexus wrote to this driver
        bool exited = false;
        bool input_closed = false;

    private:
        SeatHost& host_;
        std::string seat_;
        std::int64_t pid_;
    };

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>&, std::unique_ptr<ProcessHandle>& out) override {
        std::string seat;
        for (const char* s : {"s1", "s2"}) {
            if (spec.cwd.find(std::string("/") + s + "/") != std::string::npos) seat = s;
        }
        if (seat.empty()) return Status::refused("fake host: no session in cwd " + spec.cwd);
        auto h = std::make_unique<Handle>(*this, seat, next_pid_++);
        handles_[seat] = h.get();
        out = std::move(h);
        return Status::ok();
    }
    void say(const std::string& seat, std::string line) {
        auto it = handles_.find(seat);
        if (it != handles_.end()) it->second->lines.push_back(std::move(line));
    }
    // The seat's fake driver, or none (never started, or reaped).
    Handle* find(const std::string& seat) {
        auto it = handles_.find(seat);
        return it == handles_.end() ? nullptr : it->second;
    }
    // The driver exits by itself, as one whose input was closed does.
    void exit(const std::string& seat) {
        if (Handle* h = find(seat)) h->exited = true;
    }
    unsigned spawns() const { return static_cast<unsigned>(next_pid_ - 7001); }

private:
    std::map<std::string, Handle*> handles_;
    std::int64_t next_pid_ = 7001;
};

}  // namespace nexus::app::drivers::test
