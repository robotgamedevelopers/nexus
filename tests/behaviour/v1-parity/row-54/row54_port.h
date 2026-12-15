// PORTS row 54 (v1.0.21, PR #1043): the v2 names for v1's cross-swap housekeeping adoption, in one place.
// v1 (src/server/housekeeping.{h,cpp}, server.cpp at main 01058c7a) has three pieces v2's app/jobs lacks at 2542e007f:
// the status a run writes naming its process (runningText/runningFrom), a Schedule that can adopt a run its image
// before started, and the server's adopt and busy wording. v2 has only verify_housekeep_adopt (the pid + start check).
//
// The port defines NEXUS_APP_JOBS_HK_ADOPT in app/jobs/jobs.h and maps its names here; this file is the only one in
// row-54's test that knows v2's names, so the fixture and test stay as v1 wrote the behaviour. Until then ported() is
// false and every case that needs these pieces is reported as missing in v2 (a failure, by design).
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "jobs/jobs.h"

namespace row54 {

struct Run {
    std::int64_t pid = 0;
    std::int64_t started = 0;
    std::string reason;
};
struct Space {
    std::string path;
    std::int64_t free_bytes = 0;
    std::int64_t total_bytes = 0;
};
class Schedule {
public:
    virtual ~Schedule() = default;
    virtual std::string due(std::int64_t now, const Space& space) = 0;   // "" when none is due
    virtual void adopt(const Run& run) = 0;
    virtual void ended() = 0;
    virtual bool running() const = 0;
    virtual void looked(std::int64_t now) = 0;
    virtual std::int64_t wait_seconds(std::int64_t now) const = 0;
};

#if defined(NEXUS_APP_JOBS_HK_ADOPT)
// Expected v2 shape: v1's pieces under app/jobs' Hk prefix. Rename here if the port chose other names.
namespace j = nexus::app::jobs;
inline bool ported() { return true; }
inline std::string running_text(const Run& r, bool dry_run) {
    return j::hk_running_text(j::HkAdoptRecord{r.pid, r.started, r.reason}, dry_run);
}
inline bool running_from(const std::string& status, Run& out) {
    const auto got = j::hk_running_from(status);
    if (!got) return false;
    out = Run{got->pid, got->started_unix, got->reason};
    return true;
}
inline std::string adopted_line(const Run& r) { return j::hk_adopted_line(j::HkAdoptRecord{r.pid, r.started, r.reason}); }
inline std::string busy_refusal(std::int64_t pid) { return j::hk_busy_refusal(pid); }
// v1 Settings key -> v2 value (-1 when v2 has no such setting).
inline std::int64_t setting(const std::string& key) { return j::hk_schedule_setting(j::HkScheduleSettings{}, key); }
class PortedSchedule final : public Schedule {
public:
    explicit PortedSchedule(std::int64_t started) : s_(started) {}
    std::string due(std::int64_t now, const Space& sp) override {
        const auto d = s_.due(now, {j::HkSpace{sp.path, sp.free_bytes, sp.total_bytes}}, j::HkScheduleSettings{});
        return d ? *d : std::string();
    }
    void adopt(const Run& r) override { s_.adopt(j::HkAdoptRecord{r.pid, r.started, r.reason}); }
    void ended() override { s_.ended(); }
    bool running() const override { return s_.running(); }
    void looked(std::int64_t now) override { s_.looked(now); }
    std::int64_t wait_seconds(std::int64_t now) const override { return s_.wait_seconds(now, j::HkScheduleSettings{}); }

private:
    j::HkSchedule s_;
};
inline std::unique_ptr<Schedule> make_schedule(std::int64_t started) { return std::make_unique<PortedSchedule>(started); }
#else
inline bool ported() { return false; }
inline std::string running_text(const Run&, bool) { return {}; }
inline bool running_from(const std::string&, Run&) { return false; }
inline std::string adopted_line(const Run&) { return {}; }
inline std::string busy_refusal(std::int64_t) { return {}; }
inline std::int64_t setting(const std::string&) { return -1; }
inline std::unique_ptr<Schedule> make_schedule(std::int64_t) { return nullptr; }
#endif

}  // namespace row54
