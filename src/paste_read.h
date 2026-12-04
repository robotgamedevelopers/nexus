// One Command-V's reads of the clipboard (main.cpp, View::paste): what the clipboard holds (its forms) and its text are
// asked for together, on the press, so that a text paste shows as soon as the system answers once, never after a second
// round of asking (Glenn, 2026-12-02: every visual change driven by input happens on the input event; nothing blocks
// input). Prax answers each read later, in either order (pr/app_data.h): this joins the two. What the clipboard holds
// decides as before: files, then an image (each an attachment, loading at once, #712), then text; the text read is
// used only when the clipboard's forms say text is what it holds, and dropped otherwise.
// No OS, no time: main.cpp hands it each answer and does what it says.

#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace nexus {

class PasteJoin {
public:
    enum class Step {
        Wait,       // nothing to do yet: the other answer is still to come
        Failed,     // the clipboard could not be read: say so
        Files,      // read the clipboard's files as attachments
        Image,      // read the clipboard's image as an attachment
        Text,       // paste pasteText() into the prompt
        Nothing,    // nothing to paste, or this answer came after the paste was decided
    };

    // What the clipboard holds, as its forms read answered.
    Step formsRead(bool ok, bool files, bool image, bool text) {
        if (decided_) return Step::Nothing;
        if (!ok) return decide(Step::Failed);
        if (files) return decide(Step::Files);
        if (image) return decide(Step::Image);
        if (!text) return decide(Step::Nothing);
        holdsText_ = true;
        if (!textAnswered_) return Step::Wait;
        return decide(text_ ? Step::Text : Step::Nothing);
    }

    // The clipboard's text, as its text read answered: kept (the view is valid only during the answer) until the
    // forms say whether it is the paste.
    Step textRead(bool ok, std::string_view value) {
        if (decided_ || textAnswered_) return Step::Nothing;
        textAnswered_ = true;
        if (ok && !value.empty()) text_ = std::string(value);
        if (!holdsText_) return Step::Wait;
        return decide(text_ ? Step::Text : Step::Nothing);
    }

    // The text to paste, after a Step::Text.
    const std::string& pasteText() const { return *text_; }

private:
    Step decide(Step step) {
        decided_ = true;
        if (step != Step::Text) text_.reset();
        return step;
    }
    bool decided_ = false;
    bool holdsText_ = false;
    bool textAnswered_ = false;
    std::optional<std::string> text_;
};

} // namespace nexus
