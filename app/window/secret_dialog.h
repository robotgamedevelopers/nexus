// Engine Layer A11: Secrets Entry Dialog (R240 AskCard/AskPill & R241 AI-Initiated Vault Entry).
#pragma once

#include "status.h"
#include "widget_renderer.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window {

using Status = nexus::app::store::Status;

enum class SecretPromptOutcome : std::uint8_t {
    Pending,
    Stored,
    Cancelled,
    Refused,
};

const char* secret_prompt_outcome_name(SecretPromptOutcome outcome) noexcept;
void secure_wipe_string(std::string& s) noexcept;

struct AskPillState {
    std::string key_name;
    std::string secret_bytes;
    bool masked = true;
    TextAlign text_align = TextAlign::Center;

    AskPillState() = default;
    AskPillState(const AskPillState&) = default;
    AskPillState& operator=(const AskPillState&) = default;
    AskPillState(AskPillState&&) noexcept = default;
    AskPillState& operator=(AskPillState&&) noexcept = default;
    ~AskPillState() { secure_wipe_string(secret_bytes); }

    std::string masked_display() const;
};

struct AskCardState {
    bool open = false;
    std::uint64_t tab_id = 0;
    std::string ai_name;
    std::string account;
    std::string vault_scope;
    std::string request_id;
    bool ai_initiated = false;
    std::string line;                   // what the request says of itself, in its asker's name; empty for none
    AskPillState pill;
    std::string error_message;
    // R240: VaultPage::Message ("Stored...") is permanently removed.
    bool show_confirmation_message = false;
};

struct SecretResultNotice {
    SecretPromptOutcome outcome = SecretPromptOutcome::Cancelled;
    std::string vault_scope;
    std::string key_name;
    std::string request_id;
    std::string error;

    std::string outcome_token() const;
    std::string audit_summary() const;
};

class SecretDialogController {
public:
    using SaveSecretFn =
        std::function<Status(const std::string& vault_scope, const std::string& key_name, const std::string& secret_value)>;

    [[nodiscard]] Status open_user_prompt(std::uint64_t tab_id,
                                          std::string ai_name,
                                          std::string account,
                                          std::string key_name);
    [[nodiscard]] Status open_ai_vault_prompt(std::uint64_t tab_id,
                                              std::string ai_name,
                                              std::string account,
                                              std::string key_name,
                                              std::string request_id,
                                              std::string line = {},
                                              std::size_t most_bytes = 16384);
    // What is typed is on its way: the field takes nothing until it is let go again.
    void hold(bool held) noexcept { held_ = held; }
    bool held() const noexcept { return held_; }

    // R240: Paste populates centered masked pill WITHOUT closing before Enter.
    [[nodiscard]] Status paste(std::string_view text);
    [[nodiscard]] Status type_char(char ch);
    // The field now holds `text`, as a text field with a caret of its own gives it: all of it, empty too. A line end at
    // its end goes, as in a paste; one inside it, or more than the field holds, is refused and nothing changes.
    [[nodiscard]] Status set_typed(std::string_view text);
    // What the keyboard or a paste brought, after what is there: all of it, or, when any of it cannot be, none, and the
    // card says why. A value is never stored as less than what was given.
    [[nodiscard]] Status insert_text(std::string_view text);
    void backspace();

    // R240: Enter saves; success closes immediately with zero confirmation popup;
    // failure keeps dialog open with error for retry.
    SecretPromptOutcome press_enter(const SaveSecretFn& save_fn);
    SecretResultNotice cancel(bool refused = false);

    // Builds centered masked AskPill inside AskCard Modal node in tree (zero secret bytes emitted).
    void append_to_tree(WidgetTree& tree,
                        std::uint32_t root_id,
                        std::uint32_t* out_modal_id = nullptr,
                        std::uint32_t* out_pill_id = nullptr) const;

    bool is_open() const noexcept { return card_.open; }
    const AskCardState& card() const noexcept { return card_; }
    const std::optional<SecretResultNotice>& last_notice() const noexcept { return last_notice_; }
    const std::vector<SecretResultNotice>& notices() const noexcept { return notices_; }

private:
    Status open_impl(std::uint64_t tab_id,
                     std::string ai_name,
                     std::string account,
                     std::string key_name,
                     std::string request_id,
                     bool ai_initiated,
                     std::string line,
                     std::size_t most_bytes);

    AskCardState card_;
    std::size_t most_bytes_ = 16384;
    bool held_ = false;
    std::optional<SecretResultNotice> last_notice_;
    std::vector<SecretResultNotice> notices_;
};

}  // namespace nexus::app::window
