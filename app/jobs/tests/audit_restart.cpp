// Replay each possible durable prefix of a TSV append, then write and reopen again.
#include "check.h"
#include "jobs/jobs.h"

#include <cstdio>
#include <fstream>
#include <iterator>

using namespace nexus::app::jobs;

int main(int argc, char** argv) {
    const bool trace = argc == 4 || argc == 5;
    const bool faulty = argc == 5 && std::string(argv[4]) == "--faulty-join";
    if (argc != 1 && (!trace || (argc == 5 && !faulty))) return 2;
    const std::string path = "recovery.tsv";
    if (!trace) {
        // Create from scratch and append twice using one sink, then reload.
        (void)std::remove(path.c_str());
        ManualClock clock(0);
        FileAuditSink fresh(path);
        AuditLog log(clock, &fresh);
        CHECK_OK(log.record(AuditKind::job_spawn, "a", "one", "ok"));
        CHECK_OK(log.record(AuditKind::job_exit, "a", "two", "ok"));
        const auto reopened = FileAuditSink(path).all();
        CHECK(reopened.size() == 2 && reopened[0].subject == "one" && reopened[1].seq == 2);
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
        data << ">>\n====\n";
        data.close();
        CHECK(data.good());
        std::printf("records %zu\n", second.size() + 1);
    }
    return check::finish("app_jobs_audit_restart");
}
