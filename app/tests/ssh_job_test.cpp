// Row 1.19: nexus_ssh's remote job script and its reading (app/broker/ssh_job.h), unit tests with no process, socket or
// clock. Ported from v1.0.80's drivers/rpc/test_git_grant.py SshJobs, test_own_timeout.py and test_ssh_job_cap.py
// (the parts that need no shell; app/tests/ssh_job_functional_test.cpp runs the script itself).
#include "app/broker/json.h"
#include "app/broker/ssh_job.h"
#include "tests/check.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace nexus::app::broker;
using namespace nexus::app::broker::ssh_job;

namespace {

const std::string kJob = "00000000000000c1";
constexpr std::int64_t kYear = 365LL * 86400;
constexpr std::int64_t kHuge = 10000000000000LL;

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// The words a POSIX shell reads from a line of shell_quote'd words: bare words, and '...' runs (with "'" between).
std::vector<std::string> shell_words(const std::string& line) {
    std::vector<std::string> out;
    std::string word;
    bool in_word = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == ' ') {
            if (in_word) out.push_back(word);
            word.clear();
            in_word = false;
        } else if (c == '\'') {
            const std::size_t end = line.find('\'', i + 1);
            word += line.substr(i + 1, end - i - 1);
            i = end;
            in_word = true;
        } else if (c == '"') {
            const std::size_t end = line.find('"', i + 1);
            word += line.substr(i + 1, end - i - 1);
            i = end;
            in_word = true;
        } else {
            word += c;
            in_word = true;
        }
    }
    if (in_word) out.push_back(word);
    return out;
}

JsonValue args(const std::string& json) {
    JsonValue v;
    std::string why;
    CHECK(parse_json(json, v, why));
    return v;
}

void test_the_script_carries_its_cap_and_drain() {
    std::printf("  [ssh_job] test_the_script_carries_its_cap_and_drain\n");
    CHECK(kOutCap == 1073741824ULL);
    CHECK(kDrainSeconds == 5 && kTailBytes == 131072 && kDefaultSeconds == 150 && kSlackSeconds == 60);
    const std::string s = job_script();
    CHECK(!has(s, "@OUT_CAP@") && !has(s, "@DRAIN_SECONDS@"));
    CHECK(has(s, "nexus-job-cap 1073741824 \"$3/out\""));
    CHECK(has(s, "while [ \"$k\" -lt 5 ] && draining; do"));
    const std::string small = job_script(1000, 1);
    CHECK(has(small, "nexus-job-cap 1000 \"$3/out\"") && has(small, "while [ \"$k\" -lt 1 ] && draining; do"));
    // v1's landmarks: the O_EXCL claim, the collected sweep a day on, the capper's mark, the tails it brings home.
    CHECK(has(s, "( set -C; : > \"$d.claim\" )"));
    CHECK(has(s, "-name collected -mtime +0"));
    CHECK(has(s, ": > \"$2.capped\"; cat > /dev/null; break;"));
    CHECK(has(s, "tail -c 131072 \"$d/out\" 2>/dev/null") && has(s, "\ntail -c 131072 \"$d/out\"\n"));
    CHECK(has(s, "echo \"nexus-job-exit $2 $(cat \"$d/exit\") $(wc -c < \"$d/out\")$(capped)\""));
    CHECK(s.rfind("set -u\n", 0) == 0);
}

// The script is v1.0.80's byte for byte: its template read from the v1 tree as data (never compiled).
void test_the_script_is_v1s() {
    std::ifstream in(std::string(NEXUS_REPO_ROOT) + "/drivers/rpc/nexus_rpc/broker_tools.py", std::ios::binary);
    const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string open = "JOB_SCRIPT_TEMPLATE = r\"\"\"";
    const std::size_t at = src.find(open);
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    const std::size_t end = src.find("\"\"\"", at + open.size());
    std::string v1 = src.substr(at + open.size(), end - at - open.size());
    for (const auto& [k, v] : std::vector<std::pair<std::string, std::string>>{{"@OUT_CAP@", "1073741824"},
                                                                              {"@DRAIN_SECONDS@", "5"}}) {
        for (std::size_t p = v1.find(k); p != std::string::npos; p = v1.find(k)) v1.replace(p, k.size(), v);
    }
    CHECK(v1 == job_script());
    CHECK(has(src, "OUT_CAP = 1 << 30") && has(src, "DRAIN_SECONDS = 5"));
}

void test_job_ids() {
    std::printf("  [ssh_job] test_job_ids\n");
    CHECK(valid_job_id("0123456789abcdef") && valid_job_id(kJob));
    for (const char* bad : {"", "0123456789abcde", "0123456789abcdef0", "0123456789ABCDEF", "../../etc/passwd0",
                            "0123456789abcdeg", "0123456789abcde "}) {
        CHECK(!valid_job_id(bad));
    }
    CHECK(job_id_from_bytes({0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef}) == "0123456789abcdef");
    CHECK(job_id_from_bytes({0, 0, 0, 0, 0, 0, 0, 0xc1}) == kJob);
}

void test_quoting_is_shlex_and_round_trips() {
    std::printf("  [ssh_job] test_quoting_is_shlex_and_round_trips\n");
    CHECK(shell_quote("") == "''");
    CHECK(shell_quote("nexus-job") == "nexus-job");
    CHECK(shell_quote("a/b.c:d,e@f%g+h=i_j-k") == "a/b.c:d,e@f%g+h=i_j-k");
    CHECK(shell_quote("make check") == "'make check'");
    CHECK(shell_quote("it's") == "'it'\"'\"'s'");
    CHECK(shell_quote("$HOME") == "'$HOME'");
    const std::string build = "nova-reserve run -- cmake --build build --parallel; echo 'done' \"$x\" `id` \\ \n!";
    const std::vector<std::string> run = shell_words(job_command("run", kJob, 120, build));
    CHECK(run.size() == 8);
    if (run.size() == 8) {
        CHECK(run[0] == "sh" && run[1] == "-c" && run[2] == job_script() && run[3] == "nexus-job");
        CHECK(run[4] == "run" && run[5] == kJob && run[6] == "120" && run[7] == build);
    }
    CHECK(has(job_command("run", kJob, 120, build), "nohup"));
    const std::vector<std::string> wait = shell_words(job_command("wait", kJob, 0));
    CHECK(wait.size() == 7 && wait.back() == "0");
    const std::vector<std::string> local =
        shell_words(job_command("run", kJob, 0, "true", job_script(3, 1), std::string("/srv/w/jobs dir")));
    CHECK(local.size() == 10);
    if (local.size() == 10) CHECK(local[7] == "true" && local[8].empty() && local[9] == "/srv/w/jobs dir");
    // A wait past what sh counts is sent as forever.
    CHECK(has(job_command("wait", "0123456789abcdef", kHuge) + " ", " 2147483647 "));
    CHECK(has(job_command("wait", "0123456789abcdef", kYear), " " + std::to_string(kYear)));
}

void test_the_call_is_checked_before_anything_runs() {
    std::printf("  [ssh_job] test_the_call_is_checked_before_anything_runs\n");
    JobCall call;
    std::string why;
    CHECK(parse_job_call(args(R"({"action":"run","host":"h","command":"make"})"), kJob, call, why));
    CHECK(call.verb == "run" && call.job == kJob && call.seconds == kDefaultSeconds && call.command == "make");
    CHECK(parse_job_call(args(R"({"action":"wait","host":"h","job":"0123456789abcdef","timeoutSeconds":0})"), "", call,
                         why));
    CHECK(call.verb == "wait" && call.job == "0123456789abcdef" && call.seconds == 0 && call.command.empty());
    CHECK(parse_job_call(args(R"({"action":"run","host":"h","command":"x","timeoutSeconds":31536000})"), kJob, call, why));
    CHECK(call.seconds == kYear);
    // A run takes the id the call drew, never one the AI names.
    CHECK(parse_job_call(args(R"({"action":"run","host":"h","command":"x","job":"ffffffffffffffff"})"), kJob, call, why));
    CHECK(call.job == kJob);
    struct Bad {
        const char* json;
        const char* run_job;
        const char* words;
    };
    const Bad bad[] = {
        {R"({"action":"run","host":"h","command":"x","timeoutSeconds":-1})", "00000000000000c1",
         "timeoutSeconds is a whole number of seconds, 0 or more (any length you want; there is no upper limit). It "
         "was -1."},
        {R"({"action":"run","host":"h","command":"x","timeoutSeconds":1.5})", "00000000000000c1",
         "timeoutSeconds is a whole number of seconds, 0 or more (any length you want; there is no upper limit). It "
         "was 1.5."},
        {R"({"action":"run","host":"h","command":"x","timeoutSeconds":true})", "00000000000000c1",
         "timeoutSeconds is a whole number of seconds, 0 or more (any length you want; there is no upper limit). It "
         "was True."},
        {R"({"action":"run","host":"h","command":"x","timeoutSeconds":"60"})", "00000000000000c1",
         "timeoutSeconds is a whole number of seconds, 0 or more (any length you want; there is no upper limit). It "
         "was '60'."},
        {R"({"action":"wait","host":"h"})", "", "Give the job id a run returned (16 hex digits)."},
        {R"({"action":"wait","host":"h","job":"../../etc"})", "", "Give the job id a run returned (16 hex digits)."},
        {R"({"action":"run","host":"h","command":" "})", "00000000000000c1", "Give the command to run."},
        {R"({"action":"run","host":"h"})", "00000000000000c1", "Give the command to run."},
        {R"({"action":"run","host":"h","command":"x"})", "", "The run has no job id."},
    };
    for (const Bad& b : bad) {
        why.clear();
        CHECK(!parse_job_call(args(b.json), b.run_job, call, why));
        CHECK(why == b.words);
        if (why != b.words) std::printf("    got: %s\n", why.c_str());
    }
}

void test_the_replies_say_what_the_machine_found() {
    std::printf("  [ssh_job] test_the_replies_say_what_the_machine_found\n");
    const std::string J = kJob;
    // The exit code comes home from the run or a later wait.
    JobReply r = job_reply("hetzner2", J, 150, 0, "nexus-job-started " + J + "\nnexus-job-exit " + J + " 2 11\nlink failed\n");
    CHECK(r.text == "Exit 2\nlink failed\n" && r.is_error && r.said == "exit 2");
    r = job_reply("hetzner2", J, 0, 0, "nexus-job-exit " + J + " 0 3\nok\n");
    CHECK(r.text == "Exit 0\nok\n" && !r.is_error && r.said == "exit 0");
    // Still running: the call's seconds ran out, the command did not; how to wait again.
    r = job_reply("hetzner2", J, 150, 0, "nexus-job-running " + J + " 4\nhalf");
    CHECK(!r.is_error && r.said == "running");
    CHECK(r.text == "Still running on hetzner2 as job " + J + ": the call's timeoutSeconds of 150 s ran out (timed out; "
                    "the command did not). Wait for it with nexus_ssh action wait, host hetzner2, job " + J +
                    " (timeoutSeconds 0 only looks; any length, no upper limit). Nothing was stopped. Its output so "
                    "far ends:\nhalf");
    r = job_reply("h", "0123456789abcdef", kYear, 0,
                  "nexus-job-started 0123456789abcdef\nnexus-job-running 0123456789abcdef 4\nhalf");
    CHECK(has(r.text, "timeoutSeconds of 31536000 s ran out (timed out; the command did not)"));
    CHECK(has(r.text, "no upper limit") && has(r.text, "Nothing was stopped"));
    // A long output keeps its end and says where the rest is.
    r = job_reply("hetzner2", J, 150, 0, "nexus-job-exit " + J + " 0 900000\nthe end\n");
    CHECK(r.text == "Exit 0\n[earlier output cut: 900000 bytes in all, the whole in ~/.nexus-jobs/" + J +
                        "/out on hetzner2]\nthe end\n");
    // The cap reached: said, with the bytes kept.
    r = job_reply("bench", J, 30, 0, "nexus-job-exit " + J + " 3 1065536 capped\nxxxx");
    CHECK(r.said == "exit 3" && r.is_error);
    CHECK(r.text == "Exit 3\n[earlier output cut: 1065536 bytes in all, the whole in ~/.nexus-jobs/" + J +
                        "/out on bench]\n[the out file reached its cap at 1065536 bytes; output past it was dropped, "
                        "so one job never fills its machine's disk]\nxxxx");
    r = job_reply("bench", J, 30, 0, "nexus-job-running " + J + " 1000 capped\nx");
    CHECK(r.said == "running" && has(r.text, "reached its cap at 1000 bytes"));
    r = job_reply("bench", J, 30, 0, "nexus-job-exit " + J + " 0 10\nall of it\n");
    CHECK(!has(r.text, "reached its cap") && !has(r.text, "earlier output cut"));
    // An unknown job, a job refused, a failed ssh, a call cut before the machine answered.
    r = job_reply("hetzner2", J, 150, 0, "nexus-job-unknown " + J + "\n");
    CHECK(r.is_error && r.said == "refused");
    CHECK(r.text == "hetzner2 has no job " + J + ": it never started there, or it finished and its exit code was "
                    "returned more than a day ago.");
    r = job_reply("hetzner2", J, 150, 0, "nexus-job-refused " + J + " could not make /home/x/.nexus-jobs/" + J + "\n");
    CHECK(r.is_error && r.said == "refused");
    CHECK(r.text == "The job could not start on hetzner2: could not make /home/x/.nexus-jobs/" + J + ".");
    r = job_reply("hetzner2", J, 150, 255, "ssh: connect to host hetzner2 port 22: Connection refused\n");
    CHECK(r.text == "Exit 255\nssh: connect to host hetzner2 port 22: Connection refused\n" && r.is_error &&
          r.said == "exit 255");
    r = job_reply("hetzner2", J, 150, 0, "half of it", true);
    CHECK(r.text == "Exit 0\nhalf of it\n[output truncated]" && !r.is_error);
    r = job_reply("hetzner2", J, 150, std::nullopt, "");
    CHECK(r.is_error && r.said == "timeout");
    CHECK(r.text == "Timed out after 210 s (the limit): ssh to hetzner2 did not answer in time. The command may or may "
                    "not have started there: look with nexus_ssh action wait, host hetzner2, job " + J +
                    ", timeoutSeconds 0.");
    r = job_reply("hetzner2", J, 120, std::nullopt, "nexus-job-started " + J + "\n");
    CHECK(!r.is_error && r.said == "running");
    CHECK(r.text == "Running on hetzner2 as job " + J + ": the call stopped waiting before the machine answered. Wait "
                    "for it with nexus_ssh action wait, host hetzner2, job " + J + " (timeoutSeconds 0 only looks; any "
                    "length, no upper limit). Nothing was stopped.");
    CHECK(!has(r.text, "did not finish"));
    // Killed: the wrapper ended before it wrote an exit code.
    r = job_reply("bench", J, 0, 0, "nexus-job-exit " + J + " killed 5\nhello");
    CHECK(r.is_error && r.said == "exit killed");
    CHECK(r.text == "Ended on bench with no exit code: job " + J + "'s process is gone (killed, or ended with its "
                    "session) without writing one.\nhello");
    // A shell's own words before the script's line; a line past the eighth is not the script's.
    r = job_reply("bench", J, 0, 0, "dash: 1: set: Illegal option -m\nnexus-job-exit " + J + " 0 2\nok");
    CHECK(r.text == "Exit 0\nok" && r.said == "exit 0");
    r = job_reply("bench", J, 0, 0, "1\n2\n3\n4\n5\n6\n7\n8\nnexus-job-exit " + J + " 0 2\nok");
    CHECK(r.said == "exit 0" && r.text.rfind("Exit 0\n1\n2\n", 0) == 0);
    // An exit code that is no number reads -1; a negative one is its own; leading zeros go.
    r = job_reply("bench", J, 0, 0, "nexus-job-exit " + J + " x 0\n");
    CHECK(r.said == "exit -1" && r.is_error);
    r = job_reply("bench", J, 0, 0, "nexus-job-exit " + J + " -3 0\n");
    CHECK(r.said == "exit -3");
    r = job_reply("bench", J, 0, 0, "nexus-job-exit " + J + " 007 0\n");
    CHECK(r.said == "exit 7");
    // A head line that is the last line: nothing after it.
    r = job_reply("bench", J, 0, 0, "nexus-job-exit " + J + " 0 0");
    CHECK(r.text == "Exit 0\n");
    // A count past any integer still says the earlier output was cut.
    r = job_reply("bench", J, 0, 0, "nexus-job-exit " + J + " 0 99999999999999999999999\nend");
    CHECK(has(r.text, "[earlier output cut: 99999999999999999999999 bytes in all"));
    // Bytes that are not UTF-8 read as U+FFFD, one for each ill-formed part.
    r = job_reply("bench", J, 0, 0, "nexus-job-exit " + J + " 0 4\na\xff\xe0\x80" "b");
    CHECK(r.text == "Exit 0\na\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" "b");
}

void test_utf8_replace() {
    std::printf("  [ssh_job] test_utf8_replace\n");
    CHECK(utf8_replace("plain") == "plain");
    CHECK(utf8_replace("\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80") == "\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80");
    const std::string fffd = "\xef\xbf\xbd";
    CHECK(utf8_replace("\xc0\xaf") == fffd + fffd);                // overlong lead: each byte
    CHECK(utf8_replace("\xed\xa0\x80") == fffd + fffd + fffd);     // a surrogate
    CHECK(utf8_replace("\xe2\x82") == fffd);                       // cut short at the end: one
    CHECK(utf8_replace("\xf0\x9f\x98" "a") == fffd + "a");         // cut short before a letter: one
    CHECK(utf8_replace("\xf4\x90\x80\x80") == fffd + fffd + fffd + fffd);  // past U+10FFFF
}

void test_timed_out_words() {
    std::printf("  [ssh_job] test_timed_out_words\n");
    CHECK(timed_out_words("the copy", 30) ==
          "Timed out after 30 s (the limit), killed: the copy was stopped when its timeoutSeconds ran out. Run it again "
          "with a higher timeoutSeconds (any length; there is no upper limit).");
}

}  // namespace

int main() {
    test_the_script_carries_its_cap_and_drain();
    test_the_script_is_v1s();
    test_job_ids();
    test_quoting_is_shlex_and_round_trips();
    test_the_call_is_checked_before_anything_runs();
    test_the_replies_say_what_the_machine_found();
    test_utf8_replace();
    test_timed_out_words();
    return check::finish("app_broker_ssh_job_test");
}
