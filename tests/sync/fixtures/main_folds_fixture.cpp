// Writes the fold fixtures, main-5-folds.init and main-5-setfold.actions, with the sync code of main at b68ae39f (state
// format 5, the last with bus message folds), so that sync_test checks this build against bytes that build wrote, not
// bytes this one claims it would. Not part of the build: it links against that tree's build only.
//
//   git worktree add <tree> b68ae39f && cmake -S <tree> -B <tree>/build && cmake --build <tree>/build --target sync_test
//   c++ -std=c++20 -I<tree>/src -I<tree>/schema/gen tests/sync/fixtures/main_folds_fixture.cpp \
//       <tree>/build/libnexus_sync.a <tree>/build/libnexus_wire.a -o main_folds_fixture
//   ./main_folds_fixture tests/sync/fixtures
//
// main-5-folds.init: the first diff of ada's session 3 (a bus message and a reply) with the server's folds {0
// collapsed, 7 expanded}. main-5-setfold.actions: a window's actions from 1, a SetFold collapsing entry 4 of session 3
// and then a Send of "hello" to it.

#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "sync/actions.h"
#include "sync/sessions.h"

using namespace nexus;
using namespace nexus::sync;

namespace {

EntryRef entry(EntryKind kind, std::string text) {
    return std::make_shared<const SessionEntry>(SessionEntry{kind, std::move(text), true});
}

bool write(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out << bytes;
    return static_cast<bool>(out.flush());
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: main_folds_fixture <dir>\n");
        return 2;
    }
    const std::string dir = argv[1];
    auto v = std::make_shared<SessionView>();
    v->id = 3;
    v->info = SessionInfo{"ada", "claude", {}, {}, {}};
    v->entries = {entry(EntryKind::Bus, "nexus/emma\nStatus\n\nAll green."), entry(EntryKind::AI, "ok")};
    v->folds = {{0, true}, {7, false}};
    const Sessions state({v});
    Actions actions;
    Action fold{0, ActionKind::SetFold, 3, "", "collapsed", {}};
    fold.request = 4;
    actions.add(fold);
    actions.add(Action{0, ActionKind::Send, 3, "", "hello", {}});
    if (!write(dir + "/main-5-folds.init", state.init_diff()) ||
            !write(dir + "/main-5-setfold.actions", actions.init_diff())) {
        std::fprintf(stderr, "main_folds_fixture: cannot write to %s\n", dir.c_str());
        return 1;
    }
    return 0;
}
