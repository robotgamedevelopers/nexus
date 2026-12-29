// The name a picker lists for an archived session: a goal line is not one, and a decided prompt is left as it was stored.
#include "app/engine/picker_facts.h"
#include "app/store/store.h"
#include "app/sync/session_called.h"

#include <cstdio>
#include <memory>

int main() {
    using namespace nexus::app;
    store::MemFs mem;
    std::unique_ptr<store::Store> store;
    if (!store::Store::open(mem, "picker-name", store::OpenOptions{}, store).is_ok() || !store) {
        std::fprintf(stderr, "picker session name: the store did not open\n");
        return 1;
    }
    drivers::SessionSnapshot goal_only;
    goal_only.goal = "climb the hill";
    goal_only.transcript.push_back(drivers::SessionSnapshot::TranscriptItem{
        drivers::SessionSnapshot::TranscriptItem::Kind::UserPrompt, 1, "climb the hill", false});
    if (!engine::picker_session_name(*store, goal_only, "1").empty()) {
        std::fprintf(stderr, "picker session name: a goal is the name\n");
        return 1;
    }
    drivers::SessionSnapshot decided;
    decided.goal = "draw";
    decided.transcript.push_back(drivers::SessionSnapshot::TranscriptItem{
        drivers::SessionSnapshot::TranscriptItem::Kind::UserPrompt, 1, "win", false});
    sync::CalledNames names;
    names.prompt_decided = true;
    if (!sync::write_called_names(*store, "1", names).is_ok()) {
        std::fprintf(stderr, "picker session name: decided was not stored\n");
        return 1;
    }
    if (!engine::picker_session_name(*store, decided, "1").empty()) {
        std::fprintf(stderr, "picker session name: a decided session shows a transcript name\n");
        return 1;
    }
    std::printf("picker session name: passed\n");
    return 0;
}
