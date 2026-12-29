#pragma once

#include "child_process.h"
#include "json.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <utility>

namespace nexus::app::drivers::test {

// Observe just the deferred opener at the process boundary, excluding the warmup turn.
class DeferredHost : public MockProcessHost {
public:
    using MockProcessHost::MockProcessHost;
    std::function<void()> before_prompt;
    std::size_t bytes = 0;
    bool cut_before = false;

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        const Status started = MockProcessHost::spawn(spec, fds, out);
        if (started.is_ok()) out = std::make_unique<Handle>(*this, std::move(out));
        return started;
    }

private:
    class Handle : public ProcessHandle {
    public:
        Handle(DeferredHost& host, std::unique_ptr<ProcessHandle> child) : host_(host), child_(std::move(child)) {}

        Status write_line(std::string_view line) override {
            if (!original(line)) return child_->write_line(line);
            return write_original(line).status;
        }
        ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            return original(line) ? write_original(line) : child_->write_line_with_evidence(line);
        }
        Status close_stdin() override { return child_->close_stdin(); }
        Status read_lines(int timeout, std::vector<std::string>& lines, bool& eof) override {
            return child_->read_lines(timeout, lines, eof);
        }
        bool read_slice_full() const override { return child_->read_slice_full(); }
        ProcessExit poll_exit() override { return child_->poll_exit(); }
        Status terminate(bool force) override { return child_->terminate(force); }
        bool holds_pid() const override { return child_->holds_pid(); }
        std::int64_t pid() const override { return child_->pid(); }
        void take_oversized_lines(std::vector<proto::OversizedLine>& out) override {
            child_->take_oversized_lines(out);
        }
        std::size_t stdout_line_limit() const override { return child_->stdout_line_limit(); }
        void take_stderr_lines(std::vector<std::string>& lines, std::vector<proto::OversizedLine>& over) override {
            child_->take_stderr_lines(lines, over);
        }
        void finish_stderr() override { child_->finish_stderr(); }
        Status detach_for_handover(HandoverProcessState& out) override { return child_->detach_for_handover(out); }

    private:
        static bool original(std::string_view line) {
            JsonValue request;
            if (!parse_json(line, request).is_ok() || request.get_str("method") != "turn/start") return false;
            const auto* params = request.get("params");
            return params && params->get_str("displayText") == "original";
        }

        ProcessWriteResult write_original(std::string_view line) {
            if (host_.before_prompt) host_.before_prompt();
            if (host_.cut_before) return {Status::failed("cut before original prompt"), true};
            auto result = child_->write_line_with_evidence(line);
            if (result.status.is_ok()) host_.bytes += line.size();
            return result;
        }

        DeferredHost& host_;
        std::unique_ptr<ProcessHandle> child_;
    };
};

}  // namespace nexus::app::drivers::test
