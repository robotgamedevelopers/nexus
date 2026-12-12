#include "ui_sounds.h"

#include "view.h"

namespace nexus {

void UiSounds::attach(View& view, std::function<std::string()> scope, std::function<bool()> held) {
    view_ = &view;
    scope_ = std::move(scope);
    held_ = std::move(held);
    view.playChirp = [this](const Chirp& cue) { play(cue); };
    wireQuiet();
}

void UiSounds::keep(const std::string& home, const std::string& server) {
    server_ = server;
    std::string defaults, sessions, error;
    if (!fileTabOrderStore(home + "/quiet.txt").read(&defaults, &error)) defaults.clear();
    if (!writer_) writer_ = std::make_unique<StoreWriter>();
    store_ = writer_->wrap(fileTabOrderStore(home + "/session-quiet.txt"));
    if (!store_.read(&sessions, &error)) sessions.clear();
    choices_.load(defaults, sessions);
    kept_ = true;
    wireQuiet();
}

void UiSounds::wireQuiet() {
    if (!view_ || !kept_) return;
    view_->setQuiet = [this](bool quiet) {
        const auto key = SoundChoices::key(server_, scope_ ? scope_() : std::string{});
        if (key.empty()) {
            view_->problem = "Select a connected AI conversation to change its sound.";
            return;
        }
        const auto rows = choices_.choose(key, quiet);
        audio_.setQuiet(quiet);
        std::string why;
        if (!store_.write(rows, &why)) view_->problem = why;
    };
}

void UiSounds::play(const Chirp& cue) {
    if (held_ && held_()) return;
    audio_.setQuiet(choices_.quiet(SoundChoices::key(server_, scope_ ? scope_() : std::string{})));
    audio_.play(cue, view_ ? view_->windowApp.surface.soundOverlap : kDefaultSoundOverlap);
}

} // namespace nexus
