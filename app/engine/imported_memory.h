// Where an AI's memory is once an import brought it from inside v1's directory (docs/design/import-decisions.md, kind 6):
// one memory for each AI, put where v1's `home make` has it (<home>/working-memory, v1.0.80
// src/server/one_home.cpp:193), and never a second, empty one in its place. Only for an AI whose ais.json names no memory.
// The model is app/engine/models/ImportedMemory.tla, walked by app/tests/engine_imported_memory_walk.cpp.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// The importer leaves this file, empty, beside <state>/ais/<AI>/memory; it then holds the place the memory
// was moved to, and below it those it was in before.
// No AI's wall reaches the directory it is in.
inline constexpr std::string_view kImportedMemoryMark = "memory-from-v1";

// The server ends at this point (the trace walk only).
enum class ImportedMemoryStop { None, Recorded };

// The AI's memory directory; empty when no import brought it one. `home` is its home by its real path, empty when it has
// none to itself.
//   - While notes are in <state>/ais/<AI>/memory they are the memory: moved to <home>/working-memory by one rename, the
//     place recorded first, when nothing but an empty directory is there. They stay, and are used where they are, with a
//     line in `notes`, when they cannot be moved (no home, something there already, another volume), and without one
//     when `may_move` is false (a driver handed over may be using them).
//   - Once moved, the memory is the recorded place, whatever home ais.json names later.
//   - Nothing at the recorded place: a place it was in before that has something again (a disk mounted again), else
//     <home>/working-memory with something in it that is no other AI's (the person moved the home). That is the memory from
//     then on. Else it is made again, empty, as v1 makes its own place: where it was, or, when the directory it was in is
//     gone too, where the AI works now. Each with a line in `notes`; the places before are kept in the mark.
//   - Whenever another of those places has something in it too, a line names both.
//   - `others`: the other AIs' homes and the memories ais.json names for them, by their real paths. No place in one of them,
//     and none another AI's mark has as its memory, is ever taken in place of the recorded one; with no other left, this AI's
//     start is refused. (Files somebody puts at the recorded place itself cannot be told from the memory.)
//   - A place that is there and cannot be looked into, or a mark that cannot be read, is no reason for another memory: the
//     start is refused.
[[nodiscard]] std::string imported_memory_dir(const std::string& state_dir, const std::string& ai_name,
                                              const std::string& home, bool may_move, std::vector<std::string>* notes,
                                              ImportedMemoryStop stop = ImportedMemoryStop::None,
                                              const std::vector<std::string>& others = {});

} // namespace nexus::app::engine
