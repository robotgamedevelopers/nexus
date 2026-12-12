// Replay each possible durable prefix of a TSV append, then write and reopen again.
#include "check.h"
#include "jobs/jobs.h"
#include "platform/internal.h"

#include <memory>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <fstream>
#include <iterator>

using namespace nexus::app::jobs;

namespace {
namespace platform = nexus::core::platform;
using platform::internal::AppendStop;
AppendStop stop = AppendStop::none;
bool forget = false;
bool hide_partial = false;
bool bypass_pause = false;
unsigned writes = 0;

Status inject(const std::string& path, const std::string& bytes, std::uint64_t prefix,
              bool repair, platform::AppendProgress& progress) {
    ++writes;
    Status s = platform::internal::durable_append_until(path, bytes, prefix, repair, progress, stop);
    if (hide_partial && stop == AppendStop::partial) progress = platform::AppendProgress::unchanged;
    if (forget && stop == AppendStop::file_sync) progress = platform::AppendProgress::partial;
    return s;
}

void interrupted_appends(std::ofstream* data) {
    const std::string path = "interrupted.tsv";
    if (data) *data << "Failures == <<\n";
    for (AppendStop stage : {AppendStop::before_write, AppendStop::partial, AppendStop::file_sync, AppendStop::parent_sync}) {
        for (bool reopen : {false, true}) {
            (void)std::remove(path.c_str());
            ManualClock clock(10);
            auto sink = std::make_unique<FileAuditSink>(path, inject);
            auto log = std::make_unique<AuditLog>(clock, sink.get());
            CHECK_OK(log->record(AuditKind::job_spawn, "a", "one", "ok"));
            // Simulate an OS call that transferred bytes but returned failure without reporting progress.
            hide_partial = stage == AppendStop::partial && !reopen;
            stop = stage;
            const Status result = log->record(AuditKind::job_exit, "a", "two", "ok");
            stop = AppendStop::none;
            CHECK(!result.ok());
            const bool complete = stage == AppendStop::file_sync || stage == AppendStop::parent_sync;
            const std::size_t n = complete ? 2 : 1;
            const auto live = log->entries();
            const auto sequence = log->count();
            bool paused = false;
            if (complete && !reopen) {
                const unsigned before_retry = writes;
                if (bypass_pause) {
                    // Reversed witness models a fresh writer used despite the failed flush.
                    FileAuditSink another(path, inject);
                    AuditLog unchecked(clock, &another);
                    CHECK_OK(unchecked.record(AuditKind::job_exit, "a", "unchecked", "ok"));
                } else {
                    Status retry = log->record(AuditKind::job_exit, "a", "blocked", "ok");
                    Status again = log->record(AuditKind::job_exit, "a", "still blocked", "ok");
                    paused = !retry.ok() && !again.ok() && writes == before_retry && log->count() == n;
                }
            }
            if (reopen || complete) {
                log.reset();
                sink = std::make_unique<FileAuditSink>(path);
                log = std::make_unique<AuditLog>(clock, sink.get());
            }
            const auto retry_from = log->count();
            CHECK_OK(log->record(AuditKind::job_spawn, "a", "next", "ok"));
            const auto after = log->entries();
            const auto rows = FileAuditSink(path).all();
            std::ifstream in(path, std::ios::binary);
            const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            const std::string wanted = std::string("1\t10\tjob_spawn\ta\tone\tok\t\n") +
                (complete ? "2\t10\tjob_exit\ta\ttwo\tok\t\n3" : "2") + "\t10\tjob_spawn\ta\tnext\tok\t\n";
            const bool exact = bytes == wanted && rows.size() == after.size() && !rows.empty() &&
                               rows.back().subject == "next" && rows.back().seq == n + 1 &&
                               (!complete || (rows.size() > 1 && rows[1].subject == "two" && rows[1].seq == 2));
            if (!data) {
                CHECK(paused == (complete && !reopen));
                CHECK(sequence == n);
                CHECK(live.size() == n);
                CHECK(retry_from == n);
                CHECK(after.size() == n + 1);
                CHECK(rows.size() == n + 1);
                CHECK(log->count() == n + 1);
                CHECK(exact);
            } else {
                *data << "  [stage |-> " << static_cast<int>(stage) << ", reopen |-> " << (reopen ? "TRUE" : "FALSE")
                      << ", paused |-> " << (paused ? "TRUE" : "FALSE")
                      << ", seq |-> " << sequence << ", live |-> " << live.size() << ", retry |-> " << retry_from
                      << ", finalRows |-> " << rows.size() << ", exact |-> " << (exact ? "TRUE" : "FALSE")
                      << (stage == AppendStop::parent_sync && reopen ? "]\n" : "],\n");
            }
        }
    }
    if (data) *data << ">>\n";
}

void reopen_and_continue(const std::string& log_path, ManualClock& clock) {

    // From #1392, reopening FileAuditSink resumes sequence continuity (next seq == 3, never restarts at 1).
    {
        FileAuditSink sink2(log_path);
        AuditLog audit2(clock, &sink2);
        CHECK(audit2.count() == 2);
        clock.advance(5);
        CHECK_OK(audit2.record(AuditKind::job_exit, "emma", "job-1", "ok", "code=0"));
        CHECK(audit2.count() == 3);
        const auto recs2 = audit2.entries();
        CHECK(recs2.size() == 3 && recs2[2].seq == 3);
    }

#if !defined(_WIN32)
    // From #1392, audit log created with 0600 permissions and O_NOFOLLOW refuses symlinks.
    {
        struct stat st{};
        CHECK(::stat(log_path.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == 0600);

        const std::string target = "audit_symlink_target.log";
        const std::string link = "audit_symlink.log";
        (void)std::remove(target.c_str());
        (void)std::remove(link.c_str());
        {
            std::ofstream t(target);
            t << "untouched\n";
        }
        CHECK(::symlink("audit_symlink_target.log", link.c_str()) == 0);
        FileAuditSink link_sink(link);
        CHECK(!link_sink.load_status().ok());
        AuditLog link_audit(clock, &link_sink);
        CHECK_REFUSED(link_audit.record(AuditKind::job_spawn, "emma", "job-x", "ok", ""), Code::invalid);
        CHECK(link_audit.count() == 0);
        std::ifstream verify_target(target);
        std::string content;
        CHECK(static_cast<bool>(std::getline(verify_target, content)) && content == "untouched");
        CHECK(!std::getline(verify_target, content));

        // FIFO at audit path must fail immediately without hanging (O_NONBLOCK + S_ISREG).
        const std::string fifo = "audit_fifo.log";
        (void)std::remove(fifo.c_str());
        CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
        FileAuditSink fifo_sink(fifo);
        AuditLog fifo_audit(clock, &fifo_sink);
        CHECK(!fifo_audit.record(AuditKind::job_spawn, "emma", "job-fifo", "ok", "").ok());
        CHECK(fifo_audit.count() == 0);
        (void)std::remove(fifo.c_str());
    }
#endif
}

void legacy_rows() {
    const std::string path = "legacy.tsv";
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << "-1\t1700000000\tjob_spawn\temma\tj1\tok\tneg\n"
                "18446744073709551615\t1700000000\tjob_spawn\temma\tj2\tok\tmax\n"
                "7abc\t1700000000\tjob_spawn\temma\tj3\tok\tjunk\n"
                "3\t1700000001\tjob_spawn\temma\tj4\tok\tvalid\n"
                "4\t12xyz\tjob_spawn\temma\tj5\tok\tbadts\n";
        file.close();
        CHECK(file.good());
    }
    ManualClock clock;
    FileAuditSink sink(path);
    CHECK_OK(sink.load_status());
    AuditLog log(clock, &sink);
    CHECK(log.count() == 4 && log.entries().size() == 1);
    CHECK(!sink.load_status().what.empty());
#if !defined(_WIN32)
    CHECK(::chmod(path.c_str(), 0644) == 0);
#endif
    CHECK_OK(log.record(AuditKind::job_exit, "emma", "j4", "ok"));
    CHECK(log.count() == 5);
    FileAuditSink reloaded(path);
    AuditLog fresh(clock, &reloaded);
    CHECK(fresh.count() == 5);
    CHECK_OK(fresh.record(AuditKind::job_exit, "emma", "j5", "ok"));
    CHECK(fresh.count() == 6 && fresh.entries().back().seq == 6);
#if !defined(_WIN32)
    struct stat st{};
    CHECK(::stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
#endif
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << "98\t1700000109\tjob_spawn\temma\tgood\tok\tdone\n99\t1700000110\tpartial";
        file.close();
        CHECK(file.good());
    }
    FileAuditSink partial(path);
    CHECK_OK(partial.load_status());
    CHECK(partial.all().size() == 1);
    CHECK_OK(partial.append({100, 1700000111, AuditKind::job_exit, "emma", "partial", "ok", "recovered"}));
    const auto rows = FileAuditSink(path).all();
    CHECK(rows.size() == 2 && rows[0].seq == 98 && rows[1].seq == 100);
}

void skipped_rows(std::ofstream* data) {
    const std::string path = "skipped.tsv";
    const std::string history = std::string("1\t1\tjob_spawn\ta\tone\tok\t\n") +
        std::string(8, '\0') + "garbage\n3\t3\tjob_exit\ta\tthree\tok\t\n4\t4\tunknown\ta\tfour\tok\t\n";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << history;
        out.close();
        CHECK(out.good());
    }
    ManualClock clock(5);
    FileAuditSink sink(path);
    AuditLog log(clock, &sink);
    const bool warned = sink.load_status().ok() &&
                        sink.load_status().what.find("2 skipped complete rows") != std::string::npos;
    const auto seq = log.count();
    const auto visible = log.entries().size();
    const Status duplicate = sink.append({4, 4, AuditKind::job_exit, "a", "duplicate", "ok", ""});
    CHECK_OK(log.record(AuditKind::job_spawn, "a", "five", "ok"));
    const auto rows = FileAuditSink(path).all();
    std::ifstream in(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const bool preserved = bytes == history + "5\t5\tjob_spawn\ta\tfive\tok\t\n" &&
                           rows.size() == 3 && rows.back().seq == 5;
    if (data) {
        *data << "Skipped == [warned |-> " << (warned ? "TRUE" : "FALSE") << ", high |-> " << seq
              << ", visible |-> " << visible << ", refused |-> " << (duplicate.ok() ? "FALSE" : "TRUE")
              << ", preserved |-> " << (preserved ? "TRUE" : "FALSE") << "]\n";
    } else {
        CHECK(warned);
        CHECK(visible == 2);
        CHECK(seq == 4);
        CHECK(!duplicate.ok());
        CHECK(preserved);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const bool trace = argc == 4 || argc == 5;
    const bool faulty = argc == 5 && std::string(argv[4]) == "--faulty-join";
    forget = argc == 5 && std::string(argv[4]) == "--faulty-forget";
    bypass_pause = argc == 5 && std::string(argv[4]) == "--faulty-continue";
    if (argc != 1 && (!trace || (argc == 5 && !faulty && !forget && !bypass_pause))) return 2;
    const std::string path = "recovery.tsv";
    if (!trace) {
        legacy_rows();
        // Create from scratch and append twice using one sink, then reload.
        (void)std::remove(path.c_str());
        ManualClock clock(0);
        FileAuditSink fresh(path);
        AuditLog log(clock, &fresh);
        CHECK_OK(log.record(AuditKind::job_spawn, "a", "one", "ok"));
        CHECK_OK(log.record(AuditKind::job_exit, "a", "two", "ok"));
        const auto reopened = FileAuditSink(path).all();
        CHECK(reopened.size() == 2 && reopened[0].subject == "one" && reopened[1].seq == 2);
        reopen_and_continue(path, clock);
    }
    const std::string first = "1\t0\tjob_spawn\ta\tone\tok\r\n";  // old six-column row
    const std::string second = "2\t1\tjob_exit\ta\ttwo\tok\texit\n";
    std::ofstream data;
    if (trace) {
        data.open(argv[3]);
        data << "---- MODULE AuditRestartData ----\nWidth == " << second.size() << "\nObserved == <<\n";
    }
    for (std::size_t cut = 0; cut <= second.size(); ++cut) {
        const bool complete = cut == second.size();
        const auto initial = first + second.substr(0, cut);
        {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            file << initial;
            file.close();
            CHECK(file.good());
        }
        FileAuditSink sink(path);
        const auto before = sink.all();
        ManualClock clock(2);
        AuditLog log(clock, &sink);
        if (faulty && cut == 1) {
            // Recreate appending to the torn row without repairing it.
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            file << initial << "2\t2\tjob_spawn\ta\tthree\tok\tnext\n";
            file.close();
            CHECK(file.good());
        } else {
            CHECK_OK(log.record(AuditKind::job_spawn, "a", "three", "ok", "next"));
        }
        const auto after = FileAuditSink(path).all();
        const auto expected = first + (complete ? second : "") +
                              (complete ? "3" : "2") + "\t2\tjob_spawn\ta\tthree\tok\tnext\n";
        std::ifstream in(path, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        const bool exact = bytes == expected && !after.empty() && after.front().subject == "one" &&
                           after.back().seq == after.size() && after.back().subject == "three" &&
                           (!complete || (after.size() > 1 && after[1].subject == "two"));
        if (!trace) {
            CHECK(before.size() == (complete ? 2u : 1u));
            CHECK(after.size() == before.size() + 1);
            CHECK(exact);
        } else {
            data << "  [cut |-> " << cut << ", loaded |-> " << before.size() << ", finalRows |-> "
                 << after.size() << ", exact |-> " << (exact ? "TRUE" : "FALSE") << (complete ? "]\n" : "],\n");
        }
    }
    if (trace) {
        data << ">>\n";
        interrupted_appends(&data);
        skipped_rows(&data);
        data << "====\n";
        data.close();
        CHECK(data.good());
        std::printf("records %zu\n", second.size() + 10);
    } else {
        interrupted_appends(nullptr);
        skipped_rows(nullptr);
    }
    return check::finish("app_jobs_audit_restart");
}
