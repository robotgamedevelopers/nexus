// The one place a key press becomes a chord: a key as core sends it (core/interface/interface.h Input: macOS characters,
// X11 keysyms, Windows virtual keys) to the chord the game's rules bind ("Command+Shift+C", "ArrowUp"), in the one
// spelling of scripts/views/window_config.star normal_chord. Which chord does what is the game's (window_rules.star).
//
// The names and the key each one is are v1.0.80's: the toolkit's key names (prAppKeyName) and src/window_app.cpp chord,
// with Command and Option by key position (src/style.h kCommand, kOption: the key left of the space bar is Command, Alt
// on a PC keyboard, and the one left of that Option, the Windows key on a PC).
#pragma once

#include "core/interface/interface.h"

#include <cstdint>
#include <string>

namespace nexus::app::engine {

enum class KeyPlatform : std::uint8_t { Mac, Linux, Windows };

#if defined(__APPLE__)
inline constexpr KeyPlatform kHostKeyPlatform = KeyPlatform::Mac;
#elif defined(_WIN32)
inline constexpr KeyPlatform kHostKeyPlatform = KeyPlatform::Windows;
#else
inline constexpr KeyPlatform kHostKeyPlatform = KeyPlatform::Linux;
#endif

// The platform as the rules name it: "macos", "linux" or "windows".
const char* key_platform_name(KeyPlatform platform) noexcept;

// The key's name: "ArrowUp", "Enter", "F5", or its character, a letter in capitals. Empty for a modifier alone and a
// key with no name.
std::string key_name(const core::interface::Input& input, KeyPlatform platform = kHostKeyPlatform);

// A modifier by itself, or a lock key: held or pressed, it is not yet the person doing anything.
bool modifier_alone(const core::interface::Input& input, KeyPlatform platform = kHostKeyPlatform);

// The key with its modifiers, Command, Option, Control, Shift in that order; caps lock is none. Empty as key_name's.
std::string key_chord(const core::interface::Input& input, KeyPlatform platform = kHostKeyPlatform);

// Whether the key may type a character, on any layout: a character's key, or Space, unless Command alone is held with it
// (with Option or Control beside it, a key may type one too: Option on a Mac, AltGr on a PC), or, on Windows, Alt (Alt codes). A key with no name counts.
// What is typed where a secret goes, or at a locked window, is never given to the game.
bool key_may_type(const core::interface::Input& input, KeyPlatform platform = kHostKeyPlatform);

// The key press as the game's event takes it (scripts/views/window.star): {"kind": "key", "chord", "repeat"}, a held
// key's repeats marked, for the rules to leave alone.
std::string window_key_event_json(const core::interface::Input& input);

}  // namespace nexus::app::engine
