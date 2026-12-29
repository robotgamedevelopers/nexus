#include "secret_dialog.h"

#include "common/ai_name.h"

#include <algorithm>
#include <utility>

namespace nexus::app::window {

namespace {

constexpr std::size_t kMaxSecretBytes = 16384;

bool is_safe_segment(std::string_view v) noexcept {
    if (v.empty() || v.size() > 128) return false;
    if (v == "." || v == ".." || v.find("..") != std::string_view::npos) return false;
    for (char rc : v) {
        const unsigned char c = static_cast<unsigned char>(rc);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.' || c == ':';
        if (!ok) return false;
    }
    return true;
}

// The AI half of vault/<ai>/<account> is an AI name, so it takes the AI name rule the bus, broker and wall spec share
// (app/common/ai_name.h): the AI name character set (no ':'), no leading '-' or '.', and no name Windows would alter
// or alias. The account and key segments are not AI names and keep is_safe_segment.
bool is_safe_ai_name(std::string_view v) noexcept {
    if (v.empty() || v.size() > 64) return false;
    if (v.front() == '-' || v.front() == '.') return false;
    for (char rc : v) {
        const unsigned char c = static_cast<unsigned char>(rc);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-' || c == '.';
        if (!ok) return false;
    }
    return nexus::app::ai_name::windows_alias_reason(v) == nullptr;
}

const char* safe_secret_save_error(Status::Code code) noexcept {
    switch (code) {
    case Status::Code::Ok: return "";
    case Status::Code::Refused: return "Vault refused value. Press Enter to retry.";
    case Status::Code::NotFound: return "Vault destination unavailable. Press Enter to retry.";
    case Status::Code::Busy: return "Vault busy. Press Enter to retry.";
    case Status::Code::Conflict: return "Vault state changed. Press Enter to retry.";
    case Status::Code::Failed: break;
    case Status::Code::Uncertain: break;  // a resend of the same secret is harmless, so the Failed answer holds
    }
    return "Could not save secret. Press Enter to retry.";
}

}  // namespace

namespace {

// `line` in pieces the card's width holds: a drawn text does not wrap. Broken at a space where there is one, never inside
// a character, and nothing left out.
std::vector<std::string> lines_of(std::string_view line) {
    constexpr std::size_t kWide = 44;
    std::vector<std::string> out;
    while (!line.empty()) {
        std::size_t cut = line.size();
        if (cut > kWide) {
            cut = line.rfind(' ', kWide);
            if (cut == std::string_view::npos || cut == 0) {
                cut = kWide;
                while (cut > 1 && (static_cast<unsigned char>(line[cut]) & 0xC0U) == 0x80U) --cut;
            }
        }
        out.emplace_back(line.substr(0, cut));
        line.remove_prefix(cut);
        while (!line.empty() && line.front() == ' ') line.remove_prefix(1);
    }
    return out;
}

}  // namespace

const char* secret_prompt_outcome_name(SecretPromptOutcome outcome) noexcept {
    switch (outcome) {
    case SecretPromptOutcome::Pending: return "pending";
    case SecretPromptOutcome::Stored: return "stored";
    case SecretPromptOutcome::Cancelled: return "cancelled";
    case SecretPromptOutcome::Refused: return "refused";
    }
    return "cancelled";
}

void secure_wipe_string(std::string& s) noexcept {
    if (!s.empty()) {
        volatile char* p = const_cast<volatile char*>(s.data());
        for (std::size_t i = 0; i < s.size(); ++i) {
            p[i] = '\0';
        }
    }
    s.clear();
}

std::string AskPillState::masked_display() const {
    if (secret_bytes.empty()) return {};
    return std::string(secret_bytes.size(), '*');
}

std::string SecretResultNotice::outcome_token() const {
    return secret_prompt_outcome_name(outcome);
}

std::string SecretResultNotice::audit_summary() const {
    return "vault_secret scope=" + vault_scope + " key=" + key_name + " outcome=" + outcome_token();
}

Status SecretDialogController::open_user_prompt(std::uint64_t tab_id,
                                                std::string ai_name,
                                                std::string account,
                                                std::string key_name) {
    return open_impl(tab_id, std::move(ai_name), std::move(account), std::move(key_name), {}, false, {}, kMaxSecretBytes);
}

Status SecretDialogController::open_ai_vault_prompt(std::uint64_t tab_id,
                                                    std::string ai_name,
                                                    std::string account,
                                                    std::string key_name,
                                                    std::string request_id,
                                                    std::string line,
                                                    std::size_t most_bytes) {
    if (request_id.empty() || request_id.size() > 128) {
        return Status::refused("AI vault prompt requires non-empty request_id");
    }
    return open_impl(tab_id, std::move(ai_name), std::move(account), std::move(key_name), std::move(request_id), true,
                     std::move(line), most_bytes);
}

Status SecretDialogController::open_impl(std::uint64_t tab_id,
                                         std::string ai_name,
                                         std::string account,
                                         std::string key_name,
                                         std::string request_id,
                                         bool ai_initiated,
                                         std::string line,
                                         std::size_t most_bytes) {
    // A request in its own words is the whole window's, whichever tab is in front (v1.0.80 src/view.cpp): tab 0.
    if (tab_id == 0 && line.empty()) return Status::refused("secret dialog requires non-zero tab_id");
    if (!is_safe_ai_name(ai_name)) return Status::refused("invalid vault AI name");
    if (!is_safe_segment(account)) return Status::refused("invalid vault account name");
    if (!is_safe_segment(key_name)) return Status::refused("invalid vault key name");

    if (card_.open) {
        // Stella finding #1: never silently replace an active prompt or drop an overlapping caller's outcome!
        SecretResultNotice refused_notice;
        refused_notice.outcome = SecretPromptOutcome::Refused;
        refused_notice.vault_scope = "vault/" + ai_name + "/" + account;
        refused_notice.key_name = std::move(key_name);
        refused_notice.request_id = std::move(request_id);
        refused_notice.error = "busy";
        last_notice_ = refused_notice;
        notices_.push_back(std::move(refused_notice));
        return Status::refused("busy");
    }

    secure_wipe_string(card_.pill.secret_bytes);
    // Room for the longest value from the first: a string that grew as it was typed would free smaller copies of what
    // was typed so far, unwiped.
    card_.pill.secret_bytes.reserve(most_bytes);
    most_bytes_ = most_bytes;
    held_ = false;
    card_.open = true;
    card_.tab_id = tab_id;
    card_.vault_scope = "vault/" + ai_name + "/" + account;
    card_.ai_name = std::move(ai_name);
    card_.account = std::move(account);
    card_.request_id = std::move(request_id);
    card_.ai_initiated = ai_initiated;
    card_.line = std::move(line);
    card_.pill.key_name = std::move(key_name);
    card_.pill.masked = true;
    card_.pill.text_align = TextAlign::Center;
    card_.error_message.clear();
    card_.show_confirmation_message = false;
    return Status::ok();
}

Status SecretDialogController::paste(std::string_view text) {
    if (!card_.open || held_) return Status::refused("secret dialog is not open");
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    if (text.empty()) return Status::refused("pasted secret is empty");
    if (text.size() > most_bytes_) return Status::refused("pasted secret is too long");
    for (char rc : text) {
        const unsigned char c = static_cast<unsigned char>(rc);
        if (c == '\0' || c == '\r' || c == '\n') {
            return Status::refused("secret contains forbidden control byte");
        }
    }
    secure_wipe_string(card_.pill.secret_bytes);
    card_.pill.secret_bytes.assign(text.data(), text.size());
    card_.pill.text_align = TextAlign::Center;
    card_.error_message.clear();
    card_.show_confirmation_message = false;
    return Status::ok();
}

Status SecretDialogController::set_typed(std::string_view text) {
    if (!card_.open || held_) return Status::refused("secret dialog is not open");
    if (!text.empty()) return paste(text);
    secure_wipe_string(card_.pill.secret_bytes);
    card_.error_message.clear();
    return Status::ok();
}

Status SecretDialogController::type_char(char ch) {
    if (!card_.open || held_) return Status::refused("secret dialog is not open");
    const unsigned char u = static_cast<unsigned char>(ch);
    if (u < 0x20 || u == 0x7F) return Status::refused("control character rejected in secret input");
    if (card_.pill.secret_bytes.size() >= most_bytes_) return Status::refused("secret is too long");
    card_.pill.secret_bytes.push_back(ch);
    card_.pill.text_align = TextAlign::Center;
    card_.error_message.clear();
    return Status::ok();
}

Status SecretDialogController::insert_text(std::string_view text) {
    if (!card_.open || held_) return Status::refused("secret dialog is not open");
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
    for (const char ch : text) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u < 0x20 || u == 0x7F) {
            card_.error_message = "Secret must be a single line";
            return Status::refused("control character rejected in secret input");
        }
    }
    if (text.size() > most_bytes_ - card_.pill.secret_bytes.size()) {
        card_.error_message = "Secret is longer than " + std::to_string(most_bytes_ / 1024) + " KiB";
        return Status::refused("secret is too long");
    }
    card_.pill.secret_bytes.append(text);
    card_.pill.text_align = TextAlign::Center;
    card_.error_message.clear();
    return Status::ok();
}

void SecretDialogController::backspace() {
    if (!card_.open || held_ || card_.pill.secret_bytes.empty()) return;
    volatile char* p = const_cast<volatile char*>(&card_.pill.secret_bytes.back());
    *p = '\0';
    card_.pill.secret_bytes.pop_back();
    card_.error_message.clear();
}

SecretPromptOutcome SecretDialogController::press_enter(const SaveSecretFn& save_fn) {
    if (!card_.open) return SecretPromptOutcome::Refused;
    if (card_.pill.secret_bytes.empty()) {
        card_.error_message = "Secret value must not be empty";
        card_.show_confirmation_message = false;
        return SecretPromptOutcome::Pending;
    }
    if (!save_fn) {
        card_.error_message = "No vault save handler configured";
        card_.show_confirmation_message = false;
        return SecretPromptOutcome::Pending;
    }

    const Status st = save_fn(card_.vault_scope, card_.pill.key_name, card_.pill.secret_bytes);
    if (!st.is_ok()) {
        // R240 + Stella finding #2: map failure status code to a fixed safe message; never echo raw backend strings.
        card_.error_message = safe_secret_save_error(st.code());
        card_.show_confirmation_message = false;
        return SecretPromptOutcome::Pending;
    }

    SecretResultNotice notice;
    notice.outcome = SecretPromptOutcome::Stored;
    notice.vault_scope = card_.vault_scope;
    notice.key_name = card_.pill.key_name;
    notice.request_id = card_.request_id;
    last_notice_ = notice;
    notices_.push_back(notice);

    // R240: immediately close with ZERO confirmation popup ("Stored..." removed).
    secure_wipe_string(card_.pill.secret_bytes);
    card_.open = false;
    card_.show_confirmation_message = false;
    card_.error_message.clear();
    return SecretPromptOutcome::Stored;
}

SecretResultNotice SecretDialogController::cancel(bool refused) {
    SecretResultNotice notice;
    notice.outcome = refused ? SecretPromptOutcome::Refused : SecretPromptOutcome::Cancelled;
    notice.vault_scope = card_.vault_scope;
    notice.key_name = card_.pill.key_name;
    notice.request_id = card_.request_id;
    if (card_.open) {
        last_notice_ = notice;
        notices_.push_back(notice);
    }
    secure_wipe_string(card_.pill.secret_bytes);
    card_.open = false;
    card_.show_confirmation_message = false;
    card_.error_message.clear();
    return notice;
}

void SecretDialogController::append_to_tree(WidgetTree& tree,
                                            std::uint32_t root_id,
                                            std::uint32_t* out_modal_id,
                                            std::uint32_t* out_pill_id) const {
    if (out_modal_id != nullptr) *out_modal_id = kInvalidNode;
    if (out_pill_id != nullptr) *out_pill_id = kInvalidNode;
    if (!card_.open || root_id == kInvalidNode) return;

    WidgetNode modal;
    modal.kind = WidgetKind::Modal;
    modal.modal_open = true;
    const std::vector<std::string> said = lines_of(card_.line);
    modal.label = !card_.line.empty() ? card_.line      // its name; what is drawn of it is the text below
                  : card_.ai_initiated ? ("Enter Secret for " + card_.pill.key_name) : "Enter Secret";
    modal.action_id = "ask_card";
    modal.style.text_align = TextAlign::Center;
    modal.style.radius = 14.0f;
    modal.style.padding = 16.0f;
    modal.style.gap = 10.0f;
    modal.style.fixed_w = 420.0f;
    modal.style.fixed_h = (card_.error_message.empty() ? 150.0f : 186.0f) + static_cast<float>(said.size()) * 34.0f;
    const std::uint32_t mid = tree.add_node(std::move(modal), root_id);
    for (const std::string& one : said) {
        WidgetNode text;
        text.kind = WidgetKind::Text;
        text.action_id = "ask_card_line";
        text.text = one;
        text.style.text_align = TextAlign::Center;
        text.style.fixed_h = 24.0f;
        (void)tree.add_node(std::move(text), mid);
    }

    WidgetNode scope_lbl;
    scope_lbl.kind = WidgetKind::Text;
    scope_lbl.action_id = "ask_card_scope";
    // A request's own words name who asks; what it is for is the account and the name, not whose seat holds it.
    scope_lbl.text = (card_.line.empty() ? card_.vault_scope : card_.account) + " · " + card_.pill.key_name;
    scope_lbl.style.text_align = TextAlign::Center;
    scope_lbl.style.fixed_h = 24.0f;
    (void)tree.add_node(std::move(scope_lbl), mid);

    WidgetNode pill;
    pill.kind = WidgetKind::TextInput;
    pill.action_id = "ask_pill";
    pill.focusable = true;
    pill.interactive = true;
    pill.style.text_align = card_.pill.text_align;
    pill.style.radius = 20.0f;
    pill.style.fixed_h = 40.0f;
    const std::string masked = card_.pill.masked_display();
    if (masked.empty()) {
        pill.label = "Enter " + card_.pill.key_name;
    } else {
        pill.text = masked;
        pill.label = masked;
    }
    const std::uint32_t pid = tree.add_node(std::move(pill), mid);

    if (!card_.error_message.empty()) {
        WidgetNode err;
        err.kind = WidgetKind::Text;
        err.action_id = "ask_card_error";
        err.text = card_.error_message;
        err.style.text_rgba = 0xEA3D38FFu;
        err.style.text_align = TextAlign::Center;
        err.style.fixed_h = 24.0f;
        (void)tree.add_node(std::move(err), mid);
    }

    if (out_modal_id != nullptr) *out_modal_id = mid;
    if (out_pill_id != nullptr) *out_pill_id = pid;
}

}  // namespace nexus::app::window
