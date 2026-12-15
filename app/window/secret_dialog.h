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
    AskPillState& operator=(const AskPillState& other) {
        if (this != &other) {
            secure_wipe_string(secret_bytes);
            key_name = other.key_name;
            secret_bytes = other.secret_bytes;
            masked = other.masked;
            text_align = other.text_align;
        }
        return *this;
    }
    AskPillState(AskPillState&& other) noexcept
        : key_name(std::move(other.key_name)),
          secret_bytes(std::move(other.secret_bytes)),
          masked(other.masked),
          text_align(other.text_align) {
        secure_wipe_string(other.secret_bytes);
    }
    AskPillState& operator=(AskPillState&& other) noexcept {
        if (this != &other) {
            secure_wipe_string(secret_bytes);
            key_name = std::move(other.key_name);
            secret_bytes = std::move(other.secret_bytes);
            masked = other.masked;
            text_align = other.text_align;
            secure_wipe_string(other.secret_bytes);
        }
        return *this;
    }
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
                                              std::string request_id);

    // R240: Paste populates centered masked pill WITHOUT closing before Enter.
    [[nodiscard]] Status paste(std::string_view text);
    [[nodiscard]] Status type_char(char ch);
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
                     bool ai_initiated);

    AskCardState card_;
    std::optional<SecretResultNotice> last_notice_;
    std::vector<SecretResultNotice> notices_;
};

}  // namespace nexus::app::window
