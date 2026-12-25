// What a paste or a drop is taken as. v1.0.80 src/paste_read.h PasteJoin, once both of its
// answers are already in one input: a failed read, else the files, else an image, else the text.
// A paste of files does not also insert the text. No clock and no bytes: the caller reads, attaches, and says so.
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

inline PromptFileStep prompt_file_step(bool read_failed, bool has_files, bool has_image,
                                       bool has_text) noexcept {
    if (read_failed) return PromptFileStep::Failed;
    if (has_files) return PromptFileStep::Files;
    if (has_image) return PromptFileStep::Image;
    if (has_text) return PromptFileStep::Text;
    return PromptFileStep::Nothing;
}

}  // namespace nexus::app::engine
