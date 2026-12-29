#pragma once

#include "protocol.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

// What Antigravity says as reply text and is not the AI's words (v1.0.80 backends.py 212-376, 2476-2540, 2581-2610):
// the account's quota notice ("Individual quota reached. ... Resets in 1h29m53s."), Google's demand that the account be
// verified, and its agent executor error. agy ends none of them as a failed prompt, and holds the prompt open after
// some of the last. So a step's opening words are kept back until they can be none of these; the model's own words are
// never read as one: a quota notice is the whole of the text, a verification notice opens with agy's warning sign.
class AgyReply {
public:
    struct Said {
        std::string text;                   // the AI's words, to show
        std::optional<proto::Error> error;  // the turn's failure; with ErrorCode::AccountVerification, notice is said first
        std::string notice;                 // for the person, in the tab: the verification link
    };

    Said chunk(std::string_view piece, std::uint64_t turn, std::uint64_t now_ms);
    // The step or the prompt has ended: what is kept back is what it is.
    Said release(std::uint64_t turn, std::uint64_t now_ms);
    // A new step: its opening is kept back again.
    void step_ended() { holding_ = true; }
    void turn_opened() {
        held_.clear();
        holding_ = true;
    }
    bool keeps_back() const { return !held_.empty(); }

private:
    std::string held_;
    bool holding_ = true;
};

// Whether an RPC error of Antigravity's is Google's VALIDATION_REQUIRED, and then the turn's failure.
std::optional<AgyReply::Said> agy_verification_error(const JsonValue& error, std::uint64_t turn);

// backends.py verification_text, from Google's VALIDATION_REQUIRED details (an error body or its text) or from a
// google.com link in the words.
std::string agy_verification_text(const JsonValue* details, std::string_view words);

} // namespace nexus::app::drivers
