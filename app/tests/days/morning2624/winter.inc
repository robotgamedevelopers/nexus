// Command-L opens the same list as /load and leaves the existing draft intact.
// Keep Field's driver and Winter's driver distinct even though both use the same AI.
const S scenario(mode);
write_fixture(state / "archive-scene", scenario);
const bool held = scenario == "held" || scenario == "bare";
const unsigned field = seed + 5, winter = seed + 10;
const S seat = seats.at(seed - 1);
const S suffix = std::to_string(seed) + "_END";
const S token = "WINTER_LINE_" + suffix;
const S draft = scenario == "bare" ? "" : "FIELD_DRAFT_" + suffix;
const S queued = "FIELD_QUEUE_" + suffix;
const S active = "FIELD_RUNNING_" + suffix;
auto session = [&](unsigned sid) { return server.drivers().session(std::to_string(sid)); };
auto pid_of = [&](unsigned sid) { return server.drivers().driver_pid(std::to_string(sid)); };
auto wire = [&](unsigned sid, const S& word) {
    std::istringstream stream(contents(flag(seat, "wire-" + std::to_string(pid_of(sid)))));
    S frame;
    unsigned count = 0;
    while (std::getline(stream, frame))
        if (frame.find(word) != S::npos) ++count;
    return count;
};
auto contains = [](const S& s, const S& part) { return s.find(part) != S::npos; };
auto seen = [&](unsigned sid, const S& word) {
    unsigned n = 0;
    for (const auto& entry : session(sid)->transcript)
        if (contains(entry.text, word)) ++n;
    return n;
};
auto pending = [&](unsigned sid) {
    Lines texts;
    const auto rec = win->window_sync()->get(sync::kKindSessionPromptQueue, std::to_string(sid));
    if (rec) require(sync::decode_session_prompt_queue(rec->value, texts), "read window queue");
    const auto sending = win->window().sending_bubbles(sid);
    texts.insert(texts.end(), sending.begin(), sending.end());
    return std::count_if(texts.begin(), texts.end(), [&](const S& text) { return contains(text, token); });
};
auto snapshot = [&](const S& at) {
    std::cerr << "WINTER " << scenario << " " << seat << " " << at
              << " shown=" << shell.tab_strip().active_tab()->session_id << " focus=" << shell.focused_composer_session()
              << " field=" << field << " winter=" << winter
              << " draft=[" << shell.draft_for_session(field).text << "]"
              << " pending=" << pending(field) << "/" << pending(winter)
              << " history=" << seen(field, token) << "/" << seen(winter, token)
              << " frames=" << wire(field, token) << "/" << wire(winter, token)
              << " problem=[" << shell.problem_lines().of(field) << "]" << std::endl;
};
auto enter = [&] {
    ci::Input k;
    k.kind = ci::InputKind::key_down;
    k.key_sym = 13;
    send_with_enter(win->window(), k);
};
auto settle = [&] {
    require(win->window().flush_composer_checkpoint_for_test().ok(), "save composer");
    require(win->pump_until([&] { return !win->window_sync()->pending_command_count(); }), "commands answered");
    win->pump();
};
auto release = [&] {
    write_fixture(state / engine::kImportGoFile, "");
    advance(1200);
    require(!server.import_held(), "release made-up AIs");
};
if (scenario == "twice" || scenario == "stale" || scenario == "later" ||
    scenario == "running" || scenario == "listed" || scenario == "again" || scenario == "change") {
#include "paired.inc"
}
require(session(field) && session(winter), "both imported sessions");
require(server.import_held() == (!after || held), "expected hold at open");
if (!after) {
    if (!held) {
        release();
        require(check(seat, "primary_ready", [&] { return idle(seat) && !io(seat).empty(); }), "primary settled");
    }
    auto tab = win->tab("ai-" + seat);
    win->select(tab);
    require(shell.select_session(tab.tab_id, field, 0).is_ok(), "open Field");
    win->pump();
    require(shell.focused_composer_session() == field && name(field) == label(field), "Field selected");
    if (!held) {
        type(active);
        enter();
        require(check(seat, "field_turn", [&] { return session(field)->open_turn && wire(field, active) == 1; }),
                "Field in a turn");
        type(queued);
        enter();
        settle();
        const auto* s = session(field);
        require(s->open_turn && s->queue.size() == 1 && s->queue.front().text == queued &&
                !writes(seat, queued), "Field has a queued prompt");
    }
    if (!draft.empty()) type(draft);
    settle();
    require(shell.draft_for_session(field).text == draft, "draft on Field");
#if defined(__APPLE__)
    key('l', ci::mod::super);
#else
    key('l', ci::mod::alt);
#endif
    const auto* menu = shell.picker();
    require(menu && menu->kind == "load" && contains(menu->rows, label(winter)), "Winter listed");
    const auto before = win->window_sync()->command_checkpoint_range().last_sequence;
    key(0xff0d);
    const bool sent = win->window_sync()->command_checkpoint_range().last_sequence == before + 1;
    require((!shell.picker() && sent) || (held && !shell.problem_lines().of(field).empty()),
            "Enter asked for Winter or visibly declined");
    // Even a full round trip cannot start a driver during the import hold.
    // In live mode keep the selection and typing in one input batch.
    if (scenario != "live") settle();
    snapshot("picked");
    const auto refusal = shell.problem_lines().of(field);
    if (held && !refusal.empty() && win->selected_session() == field) {
        // A refused selection is safe if the window says so and leaves
        // Field untouched. The person has no reason to submit to Field.
        std::cerr << "REFUSED " << seat << " [" << refusal << "]" << std::endl;
        write_fixture(state / "archive-refused", refusal);
    } else {
        type(token);
        enter();
        settle();
    }
    snapshot("submitted");
    if (!held) {
        touch(seat, "finish-" + std::to_string(pid_of(field)));
        check(seat, "field_queue_finished", [&] {
            return !session(field)->open_turn && session(field)->queue.empty() && wire(field, queued) == 1;
        });
    }
}
const bool refused = fs::exists(state / "archive-refused");
if (held) {
    snapshot(after ? "reopened_held" : "before_quit");
    unsigned on_field = 0, on_winter = 0;
    // As in prompt_outbox.cpp, inspect entries only. The sequence counter is a separate value.
    for (const auto& record : server.store().list(sync::kKindPromptOutbox, "p/")) {
        sync::PromptOutboxRecord q;
        require(sync::decode_prompt_outbox_record(record.value, q), "read submitted command");
        if (q.action == sync::kCmdSessionLoad || contains(q.prompt, token))
            std::cerr << "OUTBOX " << seat << " sid=" << q.session_id << " action=" << q.action
                      << " text=[" << q.prompt << "]" << std::endl;
        if (contains(q.prompt, token)) {
            on_field += q.session_id == std::to_string(field);
            on_winter += q.session_id == std::to_string(winter) && q.prompt == token;
        }
    }
    expect(!writes(seat, token) && !seen(field, token) && !seen(winter, token), "no_early_delivery");
    expect(!on_field && !pending(field), "nothing_for_Field");
    if (refused) expect(!on_winter && !pending(winter), "no_queue_after_refusal");
    else expect(on_winter == 1 && pending(winter) == 1 && win->selected_session() == winter, "visible_on_Winter");
    if (after) release();
}
if (refused) {
    expect(!writes(seat, token) && !seen(field, token) && !seen(winter, token), "refused_stays_unsent");
} else if (after || !held) {
    if (!after || held)
        check(seat, "delivered", [&] { return writes(seat, token) && !session(field)->open_turn && !session(winter)->open_turn; });
    advance(3000);
    snapshot("settled");
    expect(!seen(field, token) && seen(winter, token) == 1, "Winter_history_only");
    expect(writes(seat, token) == 1, "one_driver_write");
    if (!after || held) expect(!wire(field, token) && wire(winter, token) == 1, "Winter_driver_only");
    if (!held) expect(writes(seat, queued) == 1 && seen(field, queued) == 1 && !seen(winter, queued), "Field_queue_only");
}
expect(shell.draft_for_session(field).text == draft && (draft.empty() || !writes(seat, draft)), "draft_unsent");
expect(session(field)->config.account == acct(seed-1, 1) && session(winter)->config.account == acct(seed-1, 2),
       "unchanged_accounts");
require(win->window().flush_composer_checkpoint_for_test().ok(), "save before quit");
win.reset();
server.stop();
std::cerr << "ARCHIVE " << scenario << " " << seat << " " << stage << " observations=" << observations
          << " errors=" << errors << std::endl;
return errors ? 1 : 0;
