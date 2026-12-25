// What a paste or a drop is taken as. v1.0.80 src/paste_read.h PasteJoin, once both of its answers are in:
// a failed read, else the files, else an image, else the text. A paste of files does not also insert the text.
// No clock and no files: the caller reads, attaches, and says so.
//
// The prompt still takes only the text (route_input's paste). This reports that, so the order can be tested red.
#pragma once

#include <cstdint>

namespace nexus::app::engine {

enum class PromptFileStep : std::uint8_t {
    Failed,   // say so, and attach nothing
    Files,    // attach the paths, and do not insert the text
    Image,    // read the handle and attach one image
    Text,     // insert the text
    Nothing,
};

inline PromptFileStep prompt_file_step(bool read_failed, bool has_files, bool has_image, bool has_text) noexcept {
    (void)read_failed;
    (void)has_files;
    (void)has_image;
    if (has_text) return PromptFileStep::Text;
    return PromptFileStep::Nothing;
}

}  // namespace nexus::app::engine
