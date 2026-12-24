// The process table read natively (proc_table.h), on this machine: functional, it reads the real operating system.
// This test's own row is there with its parent, its name and its command line, and the kill rule reads the table:
// a pattern naming this test's own command line selects this process.
#include <cstdio>
#include <string>
#include <vector>

#include <unistd.h>

#include "check.h"
#include "nexus_kill.h"
#include "proc_table.h"

int main(int argc, char** argv) {
    (void)argc;
    std::vector<nexus::guards::ProcRow> rows;
    std::string why;
    CHECK(nexus::guards::read_process_table(rows, why));
    CHECK(rows.size() >= 2);
    const auto self = static_cast<std::int64_t>(::getpid());
    const auto parent = static_cast<std::int64_t>(::getppid());
    const nexus::guards::ProcRow* mine = nullptr;
    bool parent_seen = false;
    for (const auto& r : rows) {
        if (r.pid == self) mine = &r;
        if (r.pid == parent) parent_seen = true;
    }
    CHECK(mine != nullptr);
    CHECK(parent_seen);
    if (mine != nullptr) {
        CHECK(mine->ppid == parent);
        CHECK_DETAIL(mine->name.rfind("guards_proc", 0) == 0, mine->name);
        CHECK_DETAIL(mine->args.find("guards_proc_table_test") != std::string::npos, mine->args);
        CHECK_DETAIL(mine->args.find(argv[0]) == 0, mine->args);
    }
    // The kill rule on the real table: this process is the "server" here, so a pattern naming it is refused.
    const auto r = nexus::guards::nexus_kill_refusal(
        "pkill -f guards_proc_table_test", [&]() { return rows; }, self, -1);
    CHECK(r.has_value() && !r->hits.empty() && r->hits[0].pid == self);
    return guards_check::finish("app_guards_proc_table_test");
}
