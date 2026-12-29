#include "terminal_modes.h"

namespace nexus::app::terminals {
namespace {

constexpr std::size_t kMostParams = 64;

}  // namespace

void TerminalModes::feed(std::string_view bytes) {
    for (const char ch : bytes) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == 0x18 || c == 0x1a) {     // CAN, SUB: any sequence is cancelled
            state_ = State::Ground;
            continue;
        }
        switch (state_) {
            case State::Ground:
                if (c == 0x1b) state_ = State::Escape;
                break;
            case State::Escape:
                state_ = State::Ground;
                if (c == '[') {
                    params_.clear();
                    state_ = State::Csi;
                } else if (c == ']' || c == 'P' || c == '_' || c == '^' || c == 'X') {
                    state_ = State::String;
                } else if (c == '=') {
                    set_.insert(66);
                } else if (c == '>') {
                    set_.erase(66);
                } else if (c == 'c') {
                    set_.clear();
                } else if (c == 0x1b) {
                    state_ = State::Escape;
                }
                break;
            case State::Csi:
                if (c == 0x1b) {
                    state_ = State::Escape;
                } else if (c >= 0x40 && c <= 0x7e) {
                    finish_csi(char(c));
                    state_ = State::Ground;
                } else if (c >= 0x20 && c <= 0x3f) {
                    if (params_.size() < kMostParams) {
                        params_ += char(c);
                    } else {
                        params_ = "#";      // too long to be a mode: read to its end and dropped
                    }
                }
                break;
            case State::String:
                if (c == 0x07) state_ = State::Ground;
                else if (c == 0x1b) state_ = State::StringEscape;
                break;
            case State::StringEscape:
                state_ = c == '\\' ? State::Ground : State::String;
                break;
        }
    }
}

void TerminalModes::finish_csi(char final) {
    if (final == 'p' && params_ == "!") {   // DECSTR
        set_.clear();
        return;
    }
    if ((final != 'h' && final != 'l') || params_.empty() || params_[0] != '?') {
        return;
    }
    std::uint32_t value = 0;
    bool digits = false;
    for (std::size_t i = 1; i <= params_.size(); ++i) {
        const char c = i < params_.size() ? params_[i] : ';';
        if (c == ';') {
            if (digits && is_input_mode(value)) {
                if (final == 'h') set_.insert(value);
                else set_.erase(value);
            }
            value = 0;
            digits = false;
        } else if (c >= '0' && c <= '9') {
            value = value < 100000 ? value * 10 + std::uint32_t(c - '0') : value;
            digits = true;
        } else {
            return;     // an intermediate byte: some other sequence
        }
    }
}

std::string TerminalModes::text() const {
    std::string out;
    for (std::uint32_t m : set_) {
        if (!out.empty()) out += ',';
        out += std::to_string(m);
    }
    return out;
}

}  // namespace nexus::app::terminals
