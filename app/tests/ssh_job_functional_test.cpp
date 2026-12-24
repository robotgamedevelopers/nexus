// Row 1.19, functional (it runs /bin/sh): the real nexus_ssh job script (app/broker/ssh_job.h) under /bin/sh in a
// directory of the test's own, the jobs' directory given as the script's local base or the home it is run with.
// Nothing leaves this machine; every wait is bounded. Ported from v1.0.80's drivers/rpc/test_ssh_job_cap.py and
// test_git_grant.py SshJobs.test_one_run_of_a_job_id_starts_it_however_many_arrive_at_once.
#include "app/broker/ssh_job.h"
#include "tests/check.h"

#include <cstdio>

#if defined(_WIN32)
int main() {
    std::printf("app_broker_ssh_job_functional_test: the job script is POSIX sh, run on the fleet's machines; this "
                "test is not built for Windows\n");
    return 1;
}
#else

#include "ssh_job_sh.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using namespace nexus::app::broker::ssh_job;
using namespace ssh_job_sh;

namespace {

constexpr std::uint64_t kCap = 1000;
const std::string kJob = "00000000000000c1";

struct CapFixture {
    std::string home = make_home("ssh-job-cap");
    std::string base = home + "/jobs";
    std::string script = job_script(kCap, 1);

    JobReply call(const std::string& verb, std::int64_t seconds, const std::string& command = {}) {
        const std::string line = job_command(verb, kJob, seconds, command, script, base);
        const Ran ran = run(line, job_env(home), home, 60);
        CHECK(ran.code.has_value());
        return job_reply("bench", kJob, seconds, ran.code, ran.output);
    }
    std::string out() const { return base + "/" + kJob + "/out"; }
    ~CapFixture() {
        std::error_code ec;
        std::filesystem::remove_all(home, ec);
    }
};

// 400 KB in many writes, more than any one read of the pipe can hold, then exit 3: the out file stops at the cap (a
// read more at most), is marked capped, and the exit still comes home, saying the cap was reached.
void test_a_job_that_writes_past_the_cap_keeps_its_out_file_bounded_and_its_exit() {
    std::printf("  [ssh_job functional] past the cap: bounded, marked, exit home\n");
    CapFixture f;
    f.call("run", 0, "i=0; while [ $i -lt 400 ]; do head -c 1000 /dev/zero | tr '\\0' x; i=$((i + 1)); done; exit 3");
    const JobReply r = f.call("wait", 30);
    CHECK(r.said == "exit 3");
    const long long size = size_of(f.out());
    CHECK(size < 400000);
    CHECK(size <= static_cast<long long>(kCap) + 65536);
    CHECK(size >= static_cast<long long>(kCap));
    CHECK(exists(f.base + "/" + kJob + "/out.capped"));
    CHECK(r.text.find("reached its cap") != std::string::npos);
}

void test_a_job_under_the_cap_is_whole_and_says_no_cap() {
    std::printf("  [ssh_job functional] under the cap: whole, no cap said\n");
    CapFixture f;
    f.call("run", 0, "printf 'all of it\\n'; exit 0");
    const JobReply r = f.call("wait", 30);
    CHECK(r.said == "exit 0");
    CHECK(read_file(f.out()) == "all of it\n");
    CHECK(r.text.find("reached its cap") == std::string::npos);
    CHECK(r.text.find("all of it") != std::string::npos);
    CHECK(!exists(f.base + "/" + kJob + "/out.capped"));
}

// The end of the ssh connection is a hangup: the job, and what it starts, go on.
void test_a_hangup_ends_no_job() {
    std::printf("  [ssh_job functional] a hangup ends no job\n");
    CapFixture f;
    f.call("run", 0, "kill -HUP $$; /bin/sh -c 'kill -HUP $$; echo both alive'; exit 6");
    const JobReply r = f.call("wait", 30);
    CHECK(r.said == "exit 6");
    CHECK(r.text.find("both alive") != std::string::npos);
#if defined(__APPLE__)
    // Why the script has no nohup: what it says depends on the session this runs in (ssh_job.cpp).
    const Ran nohup = run("nohup /bin/echo ran", job_env(f.home), f.home, 30);
    std::printf("    nohup in this session: exit %d, %s\n", nohup.code.value_or(-1), nohup.output.c_str());
#endif
}

// The command ends at once with 4; a child it left behind holds its output open for 4 s. The exit comes home within
// the drain wait (1 s here), not when the child lets go.
void test_a_daemon_left_holding_the_pipe_keeps_no_job_running() {
    std::printf("  [ssh_job functional] a daemon holding the pipe keeps no job running\n");
    CapFixture f;
    f.call("run", 0, "(sleep 4 &); echo started; exit 4");
    const auto began = std::chrono::steady_clock::now();
    const JobReply r = f.call("wait", 30);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    CHECK(r.said == "exit 4");
    CHECK(took < 3.5);
    CHECK(r.text.find("started") != std::string::npos);
    // Let the left child end before the directory goes.
    CHECK(settle([&] { return exists(f.base + "/" + kJob + "/out.done"); }, 10));
}

// Eight runs of one job id at once, as a retried call overlapping the first: exactly one starts the job and the
// others are refused. Its command only writes a file; the run that starts it waits for the job's exit (instant), so
// the job has stopped writing before the next round.
void test_one_run_of_a_job_id_starts_it_however_many_arrive_at_once() {
    std::printf("  [ssh_job functional] one run of a job id starts it, however many arrive\n");
    const std::string home = make_home("ssh-job-once");
    for (int round = 0; round < 5; ++round) {
        char id[17];
        std::snprintf(id, sizeof id, "%016x", round + 1);
        const std::string job = id;
        const std::string line = job_command("run", job, 20, "echo ran >> \"" + home + "/ran-" + job + "\"");
        std::vector<Ran> said(8);
        std::vector<std::thread> runs;
        for (int k = 0; k < 8; ++k) {
            runs.emplace_back([&, k] { said[k] = run(line, job_env(home), home, 30); });
        }
        for (auto& t : runs) t.join();
        int started = 0, refused = 0;
        std::string first;
        for (const Ran& r : said) {
            if (r.output.rfind("nexus-job-started " + job, 0) == 0) {
                ++started;
                first = r.output;
            }
            if (r.output.rfind("nexus-job-refused " + job, 0) == 0) ++refused;
        }
        CHECK(started == 1 && refused == 7);
        CHECK(first.find("nexus-job-exit " + job + " 0 ") != std::string::npos);
        CHECK(read_file(home + "/ran-" + job) == "ran\n");
    }
    std::error_code ec;
    std::filesystem::remove_all(home, ec);
}

}  // namespace

int main() {
    test_a_job_that_writes_past_the_cap_keeps_its_out_file_bounded_and_its_exit();
    test_a_job_under_the_cap_is_whole_and_says_no_cap();
    test_a_hangup_ends_no_job();
    test_a_daemon_left_holding_the_pipe_keeps_no_job_running();
    test_one_run_of_a_job_id_starts_it_however_many_arrive_at_once();
    return check::finish("app_broker_ssh_job_functional_test");
}
#endif
