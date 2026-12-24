// Row 1.19: drives the real nexus_ssh job script and the server's reading of it (app/broker/ssh_job.h: job_script,
// job_command, job_reply) with a seeded random walk, and writes its trace as a TLA+ module (SshJobTraceData.tla) for
// app/models/SshJobTrace.tla, under which TLC checks that the trace is a behaviour of app/models/SshJob.tla. Ported
// from v1.0.80's drivers/rpc/ssh_job_walk.py.
//
//     app_broker_ssh_job_walk <seed> <steps> <out.tla> [--faulty-attached | --faulty-prune-exited | --faulty-uncapped]
//
// Functional: it runs /bin/sh and takes real time. The walk stands in for ssh and the machine: it runs each remote
// command line job_command builds with /bin/sh -c, in a home of its own under the current directory (tlc.cmake's
// walk directory), as sshd runs it with the login shell; nothing leaves this machine. Each job's command is a loop
// that ends with the exit code the walk writes for it (Finish). A run waits 0 seconds and a wait looks once
// (timeoutSeconds 0); a call given up is a wait of 30 seconds whose process group the walk kills while it waits, as
// a dropped connection ends the ssh; a day passing sets the job's files three days back. A write is one byte the
// job's command prints when the walk asks (a file it waits on), into a CAP-byte cap; a drain is the capper ending
// once the command has, read off its out.done mark. Each record is one step of SshJob.tla and the state after it:
// each job's directory (none, running, exited, collected, gone) and exit code read off the machine's files, what
// ended it (the walk knows), what the AI was told, read off job_reply's answers, and each out file's size and cap
// mark off its files.
//
// --faulty-attached walks nexus_ssh before SshJob.tla, whose call was the command itself (AttachedSpec): a call given
// up ends the job. --faulty-prune-exited walks a script that removes old jobs by the age of their exit file,
// collected or not (PruneExitedSpec). --faulty-uncapped walks a script whose out file has no cap that binds
// (UncappedSpec, v1 re-23a887a4). TLC must reject each trace with TraceMatches violated.
#include "app/broker/ssh_job.h"

#include <cstdio>

#if defined(_WIN32)
int main() {
    std::fprintf(stderr, "app_broker_ssh_job_walk: POSIX only\n");
    return 2;
}
#else

#include "ssh_job_sh.h"
#include "tests/walk.h"

#include <array>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <sys/time.h>

using namespace nexus::app::broker::ssh_job;
using namespace ssh_job_sh;

namespace {

const std::vector<std::string> kJobs = {"a", "b", "c", "d", "e", "f", "g", "h"};
const std::array<int, 2> kCodes = {1, 2};
constexpr std::uint64_t kCap = 3;
const std::string kHost = "bench";

std::string job_id(const std::string& j) {
    char buf[17];
    std::size_t index = 0;
    while (kJobs[index] != j) ++index;
    std::snprintf(buf, sizeof buf, "%016zx", index + 10);
    return buf;
}

void replace_all(std::string& s, const std::string& from, const std::string& to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
        s.replace(at, from.size(), to);
    }
}

struct Record {
    std::string op, j;
    int c = 0;
    std::map<std::string, std::string> job, ended_by, told;
    std::map<std::string, int> code, told_code;
    std::map<std::string, long long> out;
    std::map<std::string, bool> aged, reported, capped, piped, told_capped;
    int steps = 0;
};

class Walk {
public:
    Walk(std::uint32_t seed, int steps, std::string faulty, std::string home)
        : rng_(seed), steps_(steps), faulty_(std::move(faulty)), home_(std::move(home)), env_(job_env(home_)) {
        script_ = job_script(faulty_ != "uncapped" ? kCap : kOutCap, kDrainSeconds);
        if (faulty_ == "prune-exited") {
            replace_all(script_, "-name collected", "-name exit");
            replace_all(script_, "${f%/collected}", "${f%/exit}");
        }
        for (const auto& j : kJobs) {
            code_[j] = 0;
            ended_by_[j] = "";
            aged_[j] = false;
            told_[j] = "nothing";
            told_code_[j] = 0;
            reported_[j] = false;
            piped_[j] = false;
            told_capped_[j] = false;
            last_out_[j] = 0;
            last_capped_[j] = false;
            attached_[j] = -1;
        }
    }

    bool main() {
        while (static_cast<int>(records_.size()) < steps_) {
            const auto options = choices();
            if (options.empty()) break;
            const auto& [op, j, c] = options[rng_.below(static_cast<unsigned>(options.size()))];
            if (op != "wait") ++taken_;
            bool ok = true;
            const auto began = std::chrono::steady_clock::now();
            if (op == "start") ok = start(j);
            else if (op == "finish") ok = finish(j, c);
            else if (op == "write") ok = write(j);
            else if (op == "drain") ok = drain(j);
            else if (op == "wait") ok = wait(j);
            else if (op == "giveup") ok = give_up(j);
            else if (op == "age") ok = age(j);
            if (!ok) return false;
            record(op, j, c);
            millis_[op] += std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                                 began).count();
        }
        return true;
    }

    bool end() {
        bool ok = true;
        for (const auto& j : kJobs) write_file(home_ + "/release-" + j, "1\n");
        for (auto& [j, pid] : attached_) {
            if (pid > 0) {
                kill_started(pid);
                int status = 0;
                ::waitpid(pid, &status, 0);
                pid = -1;
            }
        }
        for (const auto& j : kJobs) {
            if (faulty_ != "attached" && std::filesystem::is_directory(folder(j))) {
                ok = settle([&] { return state(j) != "running"; }) && ok;
                ok = settle([&] { return !capper_runs(j); }) && ok;
            }
        }
        return ok;
    }

    bool write_trace(const std::string& path) const {
        std::vector<std::string> rows;
        for (const Record& r : records_) {
            std::ostringstream o;
            o << "[op |-> \"" << r.op << "\", j |-> \"" << r.j << "\", c |-> " << r.c << ", job |-> " << fn(r.job)
              << ", code |-> " << fn(r.code) << ", endedBy |-> " << fn(r.ended_by) << ", aged |-> " << fn(r.aged)
              << ", told |-> " << fn(r.told) << ", toldCode |-> " << fn(r.told_code) << ", reported |-> "
              << fn(r.reported) << ", out |-> " << fn(r.out) << ", capped |-> " << fn(r.capped) << ", piped |-> "
              << fn(r.piped) << ", toldCapped |-> " << fn(r.told_capped) << ", steps |-> " << r.steps << "]";
            rows.push_back(o.str());
        }
        std::FILE* f = std::fopen(path.c_str(), "wb");
        if (f == nullptr) return false;
        std::string jobs;
        for (const auto& j : kJobs) jobs += (jobs.empty() ? "\"" : ", \"") + j + "\"";
        std::fprintf(f,
                     "------------------------ MODULE SshJobTraceData ------------------------\n"
                     "\\* Written by app/tests/ssh_job_walk.cpp: a trace of the real nexus_ssh job script and the\n"
                     "\\* server's reading of it, for SshJobTrace.tla.\n"
                     "EXTENDS TLC\n"
                     "TraceJobs == {%s}\nTraceCodes == {1, 2}\nTraceMaxSteps == %d\nTraceCap == %llu\n"
                     "Trace == <<\n",
                     jobs.c_str(), taken_ > 1 ? taken_ : 1, static_cast<unsigned long long>(kCap));
        for (std::size_t i = 0; i < rows.size(); ++i) {
            std::fprintf(f, "    %s%s\n", rows[i].c_str(), i + 1 < rows.size() ? "," : "");
        }
        std::fprintf(f, ">>\n=============================================================================\n");
        const bool ok = std::fclose(f) == 0;
        std::map<std::string, int> kinds;
        for (const Record& r : records_) ++kinds[r.op];
        std::printf("records %zu", records_.size());
        for (const auto& [k, n] : kinds) std::printf(" %s=%d", k.c_str(), n);
        std::printf("\n");
        // How long each kind of step took in all (ms): the walk takes real time.
        std::printf("milliseconds");
        for (const auto& [k, ms] : millis_) std::printf(" %s=%lld", k.c_str(), static_cast<long long>(ms));
        std::printf("\n");
        return ok;
    }

private:
    template <class V>
    static std::string value(const V& v) {
        if constexpr (std::is_same_v<V, bool>) return v ? "TRUE" : "FALSE";
        else if constexpr (std::is_same_v<V, std::string>) return "\"" + v + "\"";
        else return std::to_string(v);
    }
    template <class V>
    static std::string fn(const std::map<std::string, V>& m) {
        std::string out = "(";
        bool first = true;
        for (const auto& [k, v] : m) {
            if (!first) out += " @@ ";
            first = false;
            out += "\"" + k + "\" :> " + value(v);
        }
        return out + ")";
    }

    std::string command(const std::string& j) const {
        const std::string release = home_ + "/release-" + j, emit = home_ + "/emit-" + j;
        return "while [ ! -e \"" + release + "\" ]; do if [ -e \"" + emit + "\" ]; then printf x; rm -f \"" + emit +
               "\"; fi; sleep 0.02; done; exit \"$(cat \"" + release + "\")\"";
    }

    std::string line(const std::string& verb, const std::string& j, std::int64_t seconds) const {
        return job_command(verb, job_id(j), seconds, verb == "run" ? command(j) : std::string(), script_);
    }

    // One call: the remote command line run as sshd runs it, read back as the server reads it.
    bool remote(const std::string& verb, const std::string& j, std::int64_t seconds = 0) {
        const Ran ran = run(line(verb, j, seconds), env_, home_, 30);
        const JobReply reply = job_reply(kHost, job_id(j), seconds, ran.code, ran.output);
        return tell(j, reply);
    }

    bool tell(const std::string& j, const JobReply& reply) {
        const bool capped = reply.text.find("reached its cap") != std::string::npos;
        if (reply.said == "running") {
            told_[j] = "running";
            told_capped_[j] = capped;
        } else if (reply.said.rfind("exit ", 0) == 0 && reply.said != "exit killed") {
            told_[j] = "exit";
            told_code_[j] = std::atoi(reply.said.c_str() + 5);
            reported_[j] = true;
            told_capped_[j] = capped;
        } else if (reply.said == "refused" && reply.text.find("has no job") != std::string::npos) {
            told_[j] = "unknown";
        } else {
            std::fprintf(stderr, "ssh_job_walk: job %s: %s: %.300s\n", j.c_str(), reply.said.c_str(),
                         reply.text.c_str());
            return false;
        }
        return true;
    }

    std::string folder(const std::string& j) const { return home_ + "/.nexus-jobs/" + job_id(j); }

    std::string state(const std::string& j) {
        if (faulty_ == "attached") {
            const pid_t pid = attached_[j];
            if (pid == -1) return "none";
            if (pid > 0) {
                int status = 0;
                if (::waitpid(pid, &status, WNOHANG) == pid) {
                    attached_code_[j] = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
                    attached_[j] = 0;
                } else {
                    return "running";
                }
            }
            return reported_[j] ? "collected" : "exited";
        }
        const std::string d = folder(j);
        if (!std::filesystem::is_directory(d)) return started_.count(j) ? "gone" : "none";
        if (exists(d + "/collected")) return "collected";
        return exists(d + "/exit") ? "exited" : "running";
    }

    void read_code(const std::string& j) {
        if (faulty_ == "attached") {
            state(j);
            if (attached_code_.count(j)) code_[j] = attached_code_[j];
            return;
        }
        const std::string exit_file = folder(j) + "/exit";
        if (exists(exit_file)) code_[j] = std::atoi(read_file(exit_file).c_str());
    }

    long long out(const std::string& j) {
        const std::string f = folder(j) + "/out";
        if (faulty_ != "attached" && exists(f)) last_out_[j] = size_of(f);
        return last_out_[j];
    }

    bool capped(const std::string& j) {
        if (faulty_ != "attached" && std::filesystem::is_directory(folder(j))) {
            last_capped_[j] = exists(folder(j) + "/out.capped");
        }
        return last_capped_[j];
    }

    bool capper_runs(const std::string& j) const {
        return std::filesystem::is_directory(folder(j)) && !exists(folder(j) + "/out.done");
    }

    void record(const std::string& op, const std::string& j, int c) {
        for (const auto& k : kJobs) read_code(k);
        Record r;
        r.op = op;
        r.j = j;
        r.c = c;
        for (const auto& k : kJobs) {
            r.job[k] = state(k);
            r.out[k] = out(k);
            r.capped[k] = capped(k);
        }
        r.code = code_;
        r.ended_by = ended_by_;
        r.aged = aged_;
        r.told = told_;
        r.told_code = told_code_;
        r.reported = reported_;
        r.piped = piped_;
        r.told_capped = told_capped_;
        r.steps = taken_;
        records_.push_back(std::move(r));
    }

    bool start(const std::string& j) {
        started_.insert(j);
        if (faulty_ == "attached") {
            // The code before SshJob.tla: the call is the command, attached to it.
            attached_[j] = ssh_job_sh::start(command(j), env_, home_, -1);
            told_[j] = "running";
        } else if (!remote("run", j)) {
            return false;
        }
        piped_[j] = true;
        return true;
    }

    bool write(const std::string& j) {
        const long long before = out(j);
        const long long want = capped(j) ? before : before + 1;
        write_file(home_ + "/emit-" + j, "");
        return settle([&] {
            return !exists(home_ + "/emit-" + j) && out(j) >= want &&
                   (faulty_ == "uncapped" || capped(j) == (out(j) >= static_cast<long long>(kCap)));
        }) || fail(j, "write");
    }

    bool finish(const std::string& j, int c) {
        // Written whole, then named: the command reads it as soon as it is there.
        write_file(home_ + "/release-" + j + ".new", std::to_string(c) + "\n");
        std::filesystem::rename(home_ + "/release-" + j + ".new", home_ + "/release-" + j);
        ended_by_[j] = "command";
        return settle([&] { return state(j) != "running"; }) || fail(j, "end");
    }

    bool drain(const std::string& j) {
        const bool ok = settle([&] { return faulty_ == "attached" || !capper_runs(j); });
        piped_[j] = false;
        return ok || fail(j, "drain");
    }

    bool wait(const std::string& j) {
        if (faulty_ == "attached") {
            const std::string s = state(j);
            if (s == "running") {
                told_[j] = "running";
            } else if (s == "exited") {
                read_code(j);
                told_[j] = "exit";
                told_code_[j] = code_[j];
                reported_[j] = true;
            }
            return true;
        }
        if (!remote("wait", j)) return false;
        if (told_[j] == "exit") aged_[j] = false;
        return true;
    }

    bool give_up(const std::string& j) {
        if (faulty_ == "attached") {
            const pid_t pid = attached_[j];
            if (pid > 0) {
                kill_started(pid);
                int status = 0;
                ::waitpid(pid, &status, 0);
                attached_code_[j] = 128 + SIGKILL;
                attached_[j] = 0;
            }
            ended_by_[j] = "call";
            return true;
        }
        const pid_t call = ssh_job_sh::start(line("wait", j, 30), env_, home_, -1);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        kill_started(call);
        int status = 0;
        ::waitpid(call, &status, 0);
        // Had the call ended the job, its exit would be written now.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return true;
    }

    bool age(const std::string& j) {
        timeval then[2];
        gettimeofday(&then[0], nullptr);
        then[0].tv_sec -= 3 * 86400;
        then[1] = then[0];
        for (const auto& entry : std::filesystem::directory_iterator(folder(j))) {
            ::utimes(entry.path().c_str(), then);
        }
        aged_[j] = true;
        return true;
    }

    bool fail(const std::string& j, const char* what) {
        std::fprintf(stderr, "ssh_job_walk: job %s did not %s within 10 s\n", j.c_str(), what);
        return false;
    }

    // Each step the walk can take now, as often as it should weigh: new jobs come slowly, so that old ones have
    // ended, been collected and aged when a run removes what is a day old.
    std::vector<std::tuple<std::string, std::string, int>> choices() {
        std::vector<std::tuple<std::string, std::string, int>> options;
        auto add = [&](const char* op, const std::string& j, int c, int times) {
            for (int i = 0; i < times; ++i) options.emplace_back(op, j, c);
        };
        for (std::size_t n = 0; n < kJobs.size(); ++n) {
            const std::string& j = kJobs[n];
            const std::string s = state(j);
            bool earlier_none = false;
            for (std::size_t k = 0; k < n; ++k) earlier_none = earlier_none || state(kJobs[k]) == "none";
            if (s == "none" && !earlier_none) add("start", j, 0, 1);
            if (s == "running") {
                for (int c : kCodes) add("finish", j, c, 1);
                if (faulty_ != "attached") add("write", j, 0, 4);
                // A call given up is one on a running job (SshJob.tla GiveUp). v1.0.80's walk offers it under the
                // drain instead (drivers/rpc/ssh_job_walk.py, since 605aae250), where GiveUp is never enabled, so
                // its traces end in a deadlock; it was offered here before that change, as now.
                if (told_[j] != "nothing") add("giveup", j, 0, 3);
            }
            if (piped_[j] && s != "running") add("drain", j, 0, 2);
            if (told_[j] != "nothing") add("wait", j, 0, 1);
            if ((s == "exited" || s == "collected") && !aged_[j] && faulty_ != "attached") add("age", j, 0, 2);
        }
        return options;
    }

    walk::Random rng_;
    int steps_;
    std::string faulty_, home_;
    std::map<std::string, std::string> env_;
    std::string script_;
    std::set<std::string> started_;
    std::map<std::string, pid_t> attached_;  // --faulty-attached: each job's process (-1 none, 0 reaped)
    std::map<std::string, int> attached_code_;
    std::map<std::string, int> code_, told_code_;
    std::map<std::string, std::string> ended_by_, told_;
    std::map<std::string, bool> aged_, reported_, piped_, told_capped_, last_capped_;
    std::map<std::string, long long> last_out_;
    int taken_ = 0;
    std::vector<Record> records_;
    std::map<std::string, long long> millis_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "attached" && args.faulty != "prune-exited" &&
        args.faulty != "uncapped") {
        std::fprintf(stderr, "ssh_job_walk: unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    const std::string home = make_home("ssh-job-walk");
    if (home.empty()) return 2;
    Walk w(args.seed, args.steps, args.faulty, home);
    bool ok = w.main();
    ok = w.end() && ok;
    ok = ok && w.write_trace(args.out);
    std::error_code ec;
    std::filesystem::remove_all(home, ec);
    return ok ? 0 : 1;
}
#endif
