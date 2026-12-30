// The picker that is open over the page: the models, the efforts, an AI's archived sessions, its accounts (v1.0.80
// src/view.h choiceKind, choiceValue, choiceTab, and accounts.dialog). The game says which there are, draws it and has its
// keys (scripts/views/window_pickers.star); here is only what is open and which row is lit.
#pragma once

#include <cstdint>
#include <string>

namespace nexus::app::window {

struct WindowPicker {
    std::string kind;           // the game's name for it; empty: none is open
    std::string value;          // the row the person moved the light to; empty: the one it opens on
    std::string rows;           // what it lists as it opened, JSON the engine made; empty: its facts are read as they are
    std::uint64_t tab_id = 0;   // the tab it opened on, and the session that showed: it goes with either (v1.0.80
    std::uint64_t session_id = 0;   // src/account_picker.h refresh), as what is picked is for that session
};

}  // namespace nexus::app::window
