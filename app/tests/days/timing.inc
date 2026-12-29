// Trace the refusal and the retry on either side of a typed command. Keep the
// second reply open so a slow poll cannot turn an interrupt into an idle stop.
const bool model_limit = seed == 119 || seed == 121 || seed == 123;
const bool before_error = seed == 122 || seed == 123 || seed == 126 || seed == 127;
const bool after_write = seed == 120 || seed == 121;
const bool batch = seed >= 128;
const bool account = seed >= 124 && seed != 130;
const bool same = seed == 124 || seed == 126 || seed == 128;
const S command = account ? (same ? "/account claude-fixture" : "/account altclaude") : "/stop";

auto type_here = [&](const S &choice) {
    // No reselect: selecting a tab pumps the server before typing begins.
    namespace ci = nexus::core::interface;
    auto &sync = *win->window_sync();
    const auto pending = sync.pending_command_count();
    const auto before = sync.command_checkpoint_range().last_sequence;
    ci::Input text;
    text.kind = ci::InputKind::text;
    text.text = choice;
    win->window().route_input(text);
    ci::Input enter;
    enter.kind = ci::InputKind::key_down;
    enter.key_sym = 13;
    send_with_enter(win->window(), enter);
    require(win->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint");
    win->render_once();
    require(sync.tick().is_ok(), "window sends command");
    const auto sent = sync.command_checkpoint_range().last_sequence;
    require(sent == before + 1 && sync.pending_command_count() == pending + 1, "one more command pending");
    trace("window_sent");
    return sent;
};

const auto pid = server.drivers().driver_pid(sid);
const auto interrupt = writes(who, "\"interrupt\"");
require(pid > 0 && current()->open_turn && writes(who, word) == 1, "original request live");
auto event = [&](const S &data) {
    auto path = flag(who, "limit-" + std::to_string(pid));
    write_fixture(path.string() + ".tmp", data);
    fs::rename(path.string() + ".tmp", path);
};
const auto line = packet.find('\n') + 1;
require(line > 0, "quota notice then result");
if (batch) {
    // A named payer is out. Both subsequent commands are sent on this
    // window before its next server pass, with no separate driver polling.
    const auto pin = type_here("/account claude-fixture");
    win->pump(1);
    require(win->pump_until([&] {
        return win->window_sync()->acked_command_watermark() >= pin && current()->account_pinned &&
               current()->open_turn;
    }), "pin the original payer");
    event(packet);
    check(who, "pinned_limit", [&] {
        return current()->limit.waits == Wait::Left && current()->queue.size() == 1 && !current()->open_turn;
    });
    trace("pinned_limit");
    const auto first = type_here("/account auto");
    require(win->window_sync()->acked_command_watermark() < first, "auto not yet acknowledged");
} else if (before_error) {
    event(packet.substr(0, line));
    check(who, "notice_collected", [&] { return !fs::exists(flag(who, "limit-" + std::to_string(pid))); });
    for (int i = 0; i < 5; ++i) {
        win->pump(1);
        usleep(1000);
    }
    require(current()->open_turn, "refused result has not arrived");
} else {
    event(packet);
    for (int i = 0; i < 500 && current()->open_turn; ++i) {
        (void)server.drivers().poll_session(sid, 0, clock.now_ms());
        usleep(1000);
    }
    require(current()->limit.chooses() && current()->queue.size() == 1 && writes(who, retry) == 0,
            "refused and queued before the choice");
    trace("refused");
}
if (after_write) {
    check(who, "retry_on_wire", [&] { return current()->open_turn && writes(who, retry) == 1; });
}
const auto sent = type_here(command);
if (batch) {
    require(win->window_sync()->pending_command_count() == 2 && current()->account_pinned &&
            current()->limit.waits == Wait::Left, "two window commands before one server pass");
}
if (before_error && !account) event(packet.substr(line));
// Service the window first, as pump_sync does before polling drivers.
win->pump(1);
if (batch) {
    trace("one_pass");
    std::cerr << "REPORT " << seed << " watermark=" << win->window_sync()->acked_command_watermark()
              << " sent=" << sent << " pending=" << win->window_sync()->pending_command_count() << std::endl;
}
check(who, "command_acked", [&] { return win->window_sync()->acked_command_watermark() >= sent; });
trace("ack");
if (before_error && account) {
    require(current()->open_turn && current()->account_pinned, "choice recorded in open turn");
    event(packet.substr(line));
}
pulse(8);
if (account) {
    check(who, "account_and_retry", [&] {
        return current()->account_pinned && (same
            ? current()->config.account == "claude-fixture" && current()->limit.waits == Wait::Left &&
              current()->queue.size() == 1 && !current()->open_turn && writes(who, retry) == 0
            : current()->config.account == "altclaude" && current()->open_turn && writes(who, retry) == 1);
    });
    if (current()->open_turn) finish(who);
    server.store().unwatch(watch);
    check(who, "pinned_choice", [&] {
        return current()->config.account == (same ? "claude-fixture" : "altclaude") && current()->account_pinned;
    });
} else {
    check(who, "stop_seen", [&] { return server.bus().stopped("ai-claude") && current()->stopped_by_person; });
    advance(12000);
    pulse(8);
    check(who, "quiescent", [&] {
        return idle(who) && current()->limit.idle() && !current()->wake_pending &&
               !current()->go_on_owed && !current()->next_account;
    });
    if (after_write)
        check(who, "interrupted", [&] { return writes(who, "\"interrupt\"") == interrupt + 1; });
    fs::remove(flag(who, "hold"));
    trace("stopped");
    server.store().unwatch(watch);
    win.reset();
    server.stop();
    require(server.open().ok(), "open after stop");
    win = std::make_unique<Desktop>(server, cfg);
    advance(3601000);
    pulse(16);
    check(who, "stays_stopped", [&] {
        return idle(who) && server.bus().stopped("ai-claude") && current()->stopped_by_person &&
               !writes(who, "Please continue") && writes(who, retry) == (after_write ? 1U : 0U);
    });
    trace("reset");
    prompt(who, "FRESH" + suffix);
    pulse(8);
    check(who, "only_fresh", [&] {
        return idle(who) && writes(who, retry) == (after_write ? 1U : 0U) && writes(who, "FRESH" + suffix) == 1;
    });
}
trace("end");
std::cerr << "TIMING " << seed << " account=" << current()->config.account << " pinned=" << current()->account_pinned
          << " model_limit=" << model_limit << " retry=" << writes(who, retry) << " command=" << command
          << " interrupts=" << writes(who, "\"interrupt\"") - interrupt << std::endl;
std::cerr << "END " << seed << " errors=" << errors << " steps=" << step << std::endl;
return errors ? 1 : 0;
