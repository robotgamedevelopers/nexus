// v1.0.80 docs/driver-protocol.md, Pasted images. The script reads the mock's
// actual input, while the desktop checks which original each AI received.
cfg.window_painter = window_prax::make_prax_painter();
reopen();
namespace keys = nexus::core::interface;
auto key = [&](unsigned sym) {
    keys::Input in;
    in.kind = keys::InputKind::key_down;
    in.key_sym = sym;
    if (sym == 13) send_with_enter(win->window(), in);
    else win->window().route_input(in);
};
auto paste = [&](const S &seat) {
    win->select(win->tab("ai-" + seat));
    const auto path = state / (seat + ".png");
    keys::Input in;
    in.kind = keys::InputKind::paste;
    if (seat == "claude") {
        int fd = ::open(path.c_str(), O_RDONLY);
        require(fd >= 0, "synthetic screenshot");
        in.image_bytes = fs::file_size(path);
        namespace cp = nexus::core::platform;
        win->window().take_clipboard(in, cp::Handle(static_cast<cp::native_handle>(fd)));
    } else {
        in.files = {path.string()};
        in.text = path.string();
        win->window().route_input(in);
    }
    win->window().finish_prompt_files({});
    check(seat, "one_picture_ready", [&] {
        const auto &images = win->shell().draft_for_session(id(seat)).quoted_images;
        return images.size() == 1 && window::ready_image(images.front());
    });
};
auto words = [&](const S &seat) { return "SCREEN_" + seat + suffix; };
auto submit = [&](const S &seat) {
    win->select(win->tab("ai-" + seat));
    keys::Input text;
    text.kind = keys::InputKind::text;
    text.text = words(seat);
    win->window().route_input(text);
    key(13);
};
#ifdef TOOL_DAY
if (seed >= 311 && seed <= 315) {
#include "friend_restart.inc"
}
#endif
auto received = [&](const S &seat) {
    check(seat, "one_prompt", [&] {
        return idle(seat) && writes(seat, words(seat)) == 1 && copies(view(seat), words(seat)) == 1;
    });
    if (seed == 304) return;
    const S name = seat == "claude" ? "pasted-image.png" : seat + ".png";
    const auto original = contents(state / (seat + ".png"));
    const auto incoming = fs::path(snap(seat)->config.project_dir) / "incoming";
    unsigned matches = 0;
    if (fs::is_directory(incoming)) {
        for (const auto &folder : fs::directory_iterator(incoming)) {
            const auto file = folder.path() / name;
            if (fs::is_regular_file(file) && contents(file) == original &&
                io(seat).find("incoming/" + folder.path().filename().string() + "/" + name) != S::npos)
                ++matches;
        }
    }
    require(matches == 1, "one unchanged original at the named path");
};
auto restart = [&] {
    win.reset();
    server.stop();
    require(server.open().ok() && server.import_held(), "open held server");
    win = std::make_unique<Desktop>(server, cfg);
};
if (seed == 302) {
    // Use the start hold to put a restart precisely between upload and read.
    require(server.store().transact([](store::Transaction &tx) {
        return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{1});
    }).is_ok(), "hold delivery");
    restart();
}
if (seed == 305) touch("claude", "hold");
paste("claude");
if (seed == 303) paste("codex");
if (seed == 304) {
    key(8);  // v1 docs/ui-configuration.md: Backspace removes the newest attachment
    win->pump();
    require(win->shell().draft_for_session(id("claude")).quoted_images.empty(), "attachment cancelled");
}
submit("claude");
if (seed == 303) submit("codex");
if (seed == 302) {
    check("claude", "uploaded_before_restart", [&] {
        const auto row = win->window_sync()->get(sync::kKindSessionPromptQueue, std::to_string(id("claude")));
        Lines queue;
        return row && sync::decode_session_prompt_queue(row->value, queue) && queue.size() == 1 &&
               queue[0].find("pasted-image.png") != S::npos && queue[0].find(words("claude")) != S::npos &&
               !writes("claude", words("claude"));
    });
    restart();
    write_fixture(state / engine::kImportGoFile, "");
    advance(1200);
}
if (seed == 305) {
    check("claude", "reply_started", [&] {
        return snap("claude")->open_turn && view("claude").find("is in progress") != S::npos;
    });
    const auto turn = snap("claude")->open_turn;
    reopen();
    require(turn && turn == snap("claude")->open_turn, "same turn after window reopen");
    finish("claude");
}
received("claude");
if (seed == 303) received("codex");
return errors ? 1 : 0;
