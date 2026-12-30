// Engine Layer A11: Window Shell & Core L7 Handover Codec (n2-app-11-window).
// Coordinates Chrome/TabStrip, ClientLock, A10 SessionCursorEngine sync, Inline Images (#1098),
// TerminalTabView, and 240 Hz WidgetRenderer across Engine swaps without drops.
#pragma once

#include "chrome.h"
#include "client_lock.h"
#include "disconnected.h"
#include "codec.h"
#include "pressed_prompts.h"
#include "prompt_history.h"
#include "secret_dialog.h"
#include "sound_events.h"
#include "dashboard_page.h"
#include "terminal_audio.h"
#include "prompt_notes.h"
#include "sent_pictures.h"
#include "problem_lines.h"
#include "transcript_control.h"
#include "transcript.h"
#include "transcript_follower.h"
#include "widget_renderer.h"
#include "window_picker.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace nexus::app::window {

enum class SessionStatusSeverity : std::uint8_t {
    Healthy = 0,
    Warning = 1,
    Error = 2,
};

struct SessionStatusBanner {
    bool active = false;
    SessionStatusSeverity severity = SessionStatusSeverity::Healthy;
    std::uint64_t session_id = 0;
    std::string code;
    std::string summary;
    std::string detail;

    bool operator==(const SessionStatusBanner& o) const noexcept {
        return active == o.active && severity == o.severity && session_id == o.session_id &&
               code == o.code && summary == o.summary && detail == o.detail;
    }
    bool operator!=(const SessionStatusBanner& o) const noexcept { return !(*this == o); }
};

[[nodiscard]] SessionStatusBanner format_session_status_banner(const sync::SessionStatusRecord& status);

enum class TabMenuKind : std::uint8_t {
    None,
    SessionMenu,
    AccountMenu,
    PhoneMenu,
    Picker,
    AccountServerDialog,
};

struct SessionArchiveTarget {
    std::uint64_t session_id = 0;
    std::string label;
    bool dirty = false;
    bool clear = false;   // the tab's only session: clear it, do not archive it
};

// The most of images and files a handover has: half of its one message (core/interface/interface.h kMaxFrameBytes, 16 MB).
inline constexpr std::size_t kHandoverImageBytes = std::size_t(8) << 20;
// The most images one prompt has in it: a handover with more is refused whole.
inline constexpr std::uint32_t kHandoverImages = 128u;

struct WindowHandoverState {
    bool lock_enabled = true;
    bool locked = true;
    std::uint64_t active_tab_id = 0;
    std::vector<TabState> tabs;
    std::vector<TabState> closed_tabs;
    std::map<std::uint64_t, DraftState> session_drafts;
    std::map<std::uint64_t, TranscriptSelection> session_selections;
    std::string find_query;
    bool phone_in_tab = false;
    VoiceBarPhase voice_phase = VoiceBarPhase::Hidden;
    bool hide_mode = true;
    std::vector<TerminalHandoverState> terminals;
    std::map<std::uint64_t, TranscriptHandoverState> session_transcripts;
    std::map<std::uint64_t, OutOfCreditsStatus> session_credits;
    std::optional<int> text_steps;
    std::vector<TabPlace> tab_places;
};

[[nodiscard]] store::Bytes encode_window_handover(const WindowHandoverState& st);
[[nodiscard]] Status decode_window_handover(store::ByteSpan data, WindowHandoverState& out);

class WindowShell {
public:
    explicit WindowShell(ChromeConfig chrome = ChromeConfig{},
                         PlatformAuthKind auth_kind = PlatformAuthKind::AppleLocalAuthentication,
                         double lock_idle_sec = 600.0,
                         bool lock_enabled = true);

    void set_authenticator(std::unique_ptr<LockAuthenticator> auth);
    void set_viewport(FormFactor ff, float width_pt, float height_pt, SafeInsets safe = {}, bool phone_in_tab = false);
    void set_voice_bar_phase(VoiceBarPhase phase) noexcept;

    [[nodiscard]] Status apply_chrome_config(const ChromeConfig& cfg);
    [[nodiscard]] Status open_tab(TabState tab);
    [[nodiscard]] Status open_ai_named_session(std::uint64_t tab_id,
                                               std::uint64_t session_id,
                                               std::string name,
                                               std::string brief);
    void on_ai_turn_finished(std::uint64_t session_id);
    [[nodiscard]] Status select_tab(std::uint64_t tab_id, double now_sec);
    // The authoritative live sessions for one AI tab, in menu order. Empty means no active session.
    [[nodiscard]] Status set_tab_sessions(std::uint64_t tab_id, std::vector<std::uint64_t> session_ids);
    const std::vector<std::uint64_t>* tab_sessions(std::uint64_t tab_id) const noexcept;
    [[nodiscard]] Status select_session(std::uint64_t tab_id, std::uint64_t session_id, double now_sec);
    [[nodiscard]] Status step_session(std::uint64_t tab_id, int direction, double now_sec = 0.0, bool wrap = true);
    std::uint64_t pending_session(std::uint64_t tab_id) const noexcept;
    [[nodiscard]] Status commit_session_selection(std::uint64_t tab_id, double now_sec);
    [[nodiscard]] Status close_tab(std::uint64_t tab_id, double now_sec);
    [[nodiscard]] Status undo_close_tab(double now_sec, std::uint64_t* out_id = nullptr);

    // Syncs Knight Rider cursor state & reply images directly from A10 WindowSync!
    void sync_from_engine(sync::WindowSync& win,
                          sync::LinkPhase link_phase,
                          std::uint64_t heard_ms_ago,
                          double dt_sec,
                          const AnimationPolicy& anim);

    // Secrets entry dialog (R240 AskCard/AskPill & R241 AI vault entry):
    void set_secret_save_handler(SecretDialogController::SaveSecretFn fn);
    [[nodiscard]] Status open_secret_prompt(std::uint64_t tab_id,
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
    [[nodiscard]] Status paste_into_secret_dialog(std::string_view text);
    SecretPromptOutcome submit_secret_dialog(const SecretDialogController::SaveSecretFn& save_fn = {});
    SecretResultNotice cancel_secret_dialog(bool refused = false);

    SecretDialogController& secret_dialog() noexcept { return secrets_; }
    const SecretDialogController& secret_dialog() const noexcept { return secrets_; }

    // A zero session id asks for the lit or shown session. An explicit id revalidates
    // the target after confirmation. The provider returns nullopt for ineligible sessions.
    using ArchiveTargetFn = std::function<std::optional<SessionArchiveTarget>(std::uint64_t, std::uint64_t)>;
    using ArchiveSubmitFn = std::function<bool(std::uint64_t, std::uint64_t)>;
    void set_session_archive_handlers(ArchiveTargetFn target, ArchiveSubmitFn submit);
    bool archive_question_open() const noexcept;
    // The question's words and the session it names (empty for an unnamed one); empty when none is open.
    std::string archive_question_label() const;
    // /logout's question, naming by name the account its conversation is on (the card shows its email): Enter signs
    // out, Escape or a press outside backs out. The engine submits the sign-out for the question's conversation.
    using LogoutSubmitFn = std::function<bool(std::uint64_t, std::uint64_t)>;
    void set_logout_submit_handler(LogoutSubmitFn submit);
    UiAction request_logout_question(std::uint64_t tab_id, std::uint64_t session_id, const std::string& account);
    bool logout_question_open() const noexcept;
    // The account the open question names, by its name; empty when none is open.
    std::string logout_question_account() const;
    QuestionOverlay logout_question(const ResponsiveMetrics& metrics) const noexcept;
    UiAction submit_logout_question(std::uint64_t tab_id, std::uint64_t session_id);
    // /help's sheet, over the whole window: only a painter that draws the cards shows it, so it is open under no other.
    void set_help(bool open) noexcept { help_ = open; }
    bool help_open() const noexcept { return help_ && painter_cards_ && lock_.draws_content(); }
    // One of the vault's pages that takes no typing (/secrets): the names, an entry, a line. As with help, only a painter
    // that draws the cards shows one.
    void set_vault_card(bool open) noexcept { vault_card_ = open; }
    bool vault_card() const noexcept { return vault_card_; }
    bool vault_card_open() const noexcept { return vault_card_ && painter_cards_ && lock_.draws_content(); }
    // The open picker, over the page of the tab in front. As with help, only a painter that draws the cards shows one, so
    // none opens under another. It goes with its tab, and when a value is asked for (settle_picker, once each round:
    // v1.0.80 src/view.cpp describeWindow).
    [[nodiscard]] Status open_picker(std::string kind, std::string rows = {});
    [[nodiscard]] bool point_picker(std::string value);
    void close_picker() noexcept;
    void settle_picker() noexcept;
    const WindowPicker* picker() const noexcept;
    // A new session's page is that session now: a picker open on the page is its picker.
    void picker_follows(std::uint64_t page, std::uint64_t session) noexcept { if (picker_.session_id == page) picker_.session_id = session; }
    // The window's painter draws the cards (the secret dialog, the archive question) and has their input: the hand-drawn
    // window draws neither. False while the painter has no window to show, when the hand-drawn ones are what the person
    // sees (app/engine/window_host.h).
    void set_painter_cards(bool drawn);
    // The server is lost (disconnected.h), and its card stands over the tab in front, a dashboard's or an AI's: nothing
    // typed, pressed or scrolled reaches that tab. Only where the painter draws the card.
    DisconnectNotice& disconnect_notice() noexcept { return disconnect_; }
    bool disconnected_holds() const noexcept;
    // The server and this window do not speak one wire: why, in the one line that says which end to update; empty for
    // none. Its card stands at once in the Disconnected card's place.
    void set_link_refusal(std::string line) { link_refusal_ = std::move(line); }
    const std::string& link_refusal() const noexcept { return link_refusal_; }
    // What the held tab had going ends: its menu, a selection being dragged or standing, a composition.
    void end_held_tab_input();
    bool painter_cards() const noexcept { return painter_cards_; }

    // R248: Per-tab menus, pickers & popups suppress prompt caret/selection while open and restore on dismissal:
    [[nodiscard]] Status open_tab_menu(std::uint64_t tab_id, TabMenuKind kind);
    void close_tab_menu(std::uint64_t tab_id = 0) noexcept;
    TabMenuKind tab_menu_for(std::uint64_t tab_id) const noexcept;
    TabMenuKind active_tab_menu() const noexcept;
    bool is_prompt_suppressed() const noexcept;

    // Lock gate:
    std::uint64_t request_unlock(double now_sec);
    void relock(LockReason why);
    void tick_lock(double now_sec);
    bool record_user_input(double now_sec);
    [[nodiscard]] Status game_attempt_lock_override(const std::string& action);

    // Declarative panel updates + Starlark DiagnosticBanner (last-good tree kept on failure):
    void set_panel_tree(std::uint32_t panel_id, WidgetTree tree);
    void set_panel_starlark_error(std::uint32_t panel_id,
                                  std::string panel_name,
                                  std::string summary,
                                  std::string detail);
    void clear_panel_starlark_error(std::uint32_t panel_id);

    RenderedFrame render_active_frame(std::uint64_t anim_step = 0,
                                      const sync::WindowSync* session_replica = nullptr,
                                      std::string_view unnamed_session = {}, bool show_native_tabs = false);
    // A native press/release pair is optional for callers that already deliver complete clicks.
    UiAction click(float px, float py, double now_sec, bool extend_selection = false,
                   bool wait_for_session_release = false);
    void move_session_menu_pointer(float px, float py, bool press = false);
    void release_session_menu_pointer(float px, float py, double now_sec);
    void cancel_session_menu_pointer() noexcept { pressed_menu_session_ = 0; }
    void move_prompt_selection(float px, float py, double now_sec);
    void cancel_prompt_selection() noexcept { prompt_drag_widget_ = kInvalidNode; }
    bool update_transcript_drag(float px, float py, bool released, double now_sec);
    void cancel_transcript_drag() noexcept;
    bool transfer_transcript_selection(double now_sec, bool (*write_text)(std::string_view));
    bool scroll_transcript_at(float x, float y, float delta_y, double now_sec);
    // Whether the last frame was the selected tab's: until then no composer of its own takes a key.
    bool active_tab_drawn() const noexcept {
        return rendered_tab_id_ != 0 && rendered_tab_id_ == tabs_.active_tab_id() && !chosen_since_frame_;
    }
    // Zero means no editable composer owns keyboard focus.
    std::uint64_t focused_composer_session() const noexcept;
    // The prompt that shows has the keyboard, as after a dialog.
    void focus_composer() { if (!secrets_.is_open()) restore_composer_focus(); }
    bool insert_committed_text(std::string_view text, double now_sec);
    bool transfer_prompt_selection(bool cut, double now_sec, bool (*write_text)(std::string_view));
    void update_composing_text(std::string_view text, std::size_t offset, std::size_t caret);
    void clear_composing_text() noexcept;
    bool transcript_find_open() const noexcept;
    bool insert_transcript_find_text(std::string_view text);
    UiAction key_press(const KeyEvent& ev, double now_sec);

    // Composer editing and submission end recall while preserving the visible draft.
    void end_prompt_history() noexcept;
    // Up (`older`) or Down in the prompt: whether it was the history's, from an empty prompt or while one is browsed.
    bool recall_prompt(bool older);
    bool browsing_prompts() const noexcept { return prompt_recall_.browsing(); }
    const PromptHistory& prompt_recall() const noexcept { return prompt_recall_; }
    // What was sent in a session, newest first, a run of one text once.
    std::vector<std::string> prompt_history(std::uint64_t session_id) const;
    // Ends a browse that no longer stands, after anything but a key of its own changed the prompt.
    void observe_prompt();
    std::uint64_t prompt_history_position(std::uint64_t session_id) const;
    // How many of the prompts the window has now stand before it.
    std::size_t prompts_before(std::uint64_t session_id, std::uint64_t position) const;
    void remember_slash_submission(std::uint64_t session_id, std::uint64_t position, std::string text, std::string echo = {});

    // Core L7 Engine swap handover:
    // With the files above the prompts while they are no more than kHandoverImageBytes and kHandoverImages; else without any.
    [[nodiscard]] store::Bytes save_handover() const;
    [[nodiscard]] Status restore_handover(store::ByteSpan data);
    void restore_handover_state(WindowHandoverState st);

    // Sub-object accessors:
    ChromeConfig& chrome_config() noexcept { return chrome_; }
    const ChromeConfig& chrome_config() const noexcept { return chrome_; }
    TabStrip& tab_strip() noexcept { return tabs_; }
    // The session menu as the last frame laid it out.
    const SessionMenuOverlay& session_menu() const noexcept { return session_menu_overlay_; }
    DashboardPageAsks& dashboard_page() noexcept { return dashboard_page_; }
    const DashboardPageAsks& dashboard_page() const noexcept { return dashboard_page_; }
    // The text scale the person chose, in whole steps from 1; none until they choose one (app/engine/text_scale.h).
    std::optional<int>& text_steps() noexcept { return text_steps_; }
    const std::optional<int>& text_steps() const noexcept { return text_steps_; }
    // Every tab's place, once one was moved into another group (app/engine/tab_layout.h); empty until then.
    std::vector<TabPlace>& tab_places() noexcept { return tab_places_; }
    const std::vector<TabPlace>& tab_places() const noexcept { return tab_places_; }
    // The tab strip as the last frame laid it out (its header band, for the window's painter).
    const StripLayout& rendered_tab_strip() const noexcept { return rendered_tab_strip_; }
    // Whether the last frame showed the header with no lock screen and no dialog or scrim that covers it (the secret
    // dialog, the archive question): the window's painter draws the header then. A menu or popup open below it keeps
    // the painter's header drawn; it only stops the header taking input (tab_header_input_clear).
    bool tab_header_shown() const noexcept { return tab_header_shown_; }
    // Whether the header takes input now, read live (not latched by the last frame): unlocked, and no dialog,
    // question, tab menu or popup is open.
    bool tab_header_input_clear() const noexcept;
    // Whether a menu or popup drawn by hand is open: the session menu too, where the painter draws none.
    bool hand_menu_open() const noexcept;
    // Whether the secret dialog is open over the active tab, read live: it covers the whole window, the header too.
    bool secret_dialog_covers() const noexcept {
        return secrets_.is_open() && (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id());
    }
    // An input of the window's painter goes through the lock as a click does: false when the window is locked or the
    // lock refuses it (idle too long). A press and a key are the person's act, and the idle time starts again; a
    // move over the header or a release (Passing) is not, so a pointer resting there never keeps the window unlocked
    // (v1.0.80 src/frame_host.cpp resetsIdle). A refused press asks to unlock, as a click does (click).
    enum class HeaderInput : std::uint8_t { Passing, Key, Press };
    bool header_input(double now_sec, HeaderInput what);
    // A click on the active tab, as the hand-drawn strip takes one (click_native_tab): on the desktop, an AI tab with
    // two or more sessions opens its session menu (v1.0.80 src/view.cpp routeSessionMenu, anchored on the active tab).
    UiAction click_active_tab(double now_sec);
    // The window's painter draws the session menu, and has its input (app/window_prax/elements/drop_menu.h): the shell
    // only knows that one shows, for the prompt under it. False while the painter draws nothing: the hand-drawn menu.
    void set_menus_painted(bool painted) noexcept { menus_painted_ = painted; }
    bool menus_painted() const noexcept { return menus_painted_; }
    // The light of a session's row (v1.0.80 src/frame_host.cpp sessionList): the look its state cursor has, grey for one
    // that has none, out of credits too.
    sync::CursorLook session_light(const sync::WindowSync& replica, std::uint64_t session_id) const;
    // An archive asked for by the input being handled is of this session, the one lit in the menu its key closed, and not of
    // the one the tab shows. The engine clears it with each input (engine.cpp route_input).
    void archive_lit_session(std::uint64_t session_id) noexcept { archive_lit_ = session_id; }
    const TabStrip& tab_strip() const noexcept { return tabs_; }
    // What the Prax transcript was last asked, and its find bar (transcript_control.h).
    TranscriptControl& transcript_control() noexcept { return transcript_control_; }
    const TranscriptControl& transcript_control() const noexcept { return transcript_control_; }
    PromptNotes& prompt_notes() noexcept { return prompt_notes_; }
    const PromptNotes& prompt_notes() const noexcept { return prompt_notes_; }
    SentPictures& sent_pictures() noexcept { return sent_pictures_; }
    const SentPictures& sent_pictures() const noexcept { return sent_pictures_; }
    // `given` bytes were to go into the session's draft and `kept` did: the conversation says so at its end, and goes there.
    void prompt_was_cut(std::uint64_t session_id, std::size_t given, std::size_t kept) {
        prompt_notes_.cut(session_id, given, kept, draft_for_session(session_id).text);
        if (transcript_control_.session() == session_id) transcript_control_.ask("bottom");
    }
    ClientLock& client_lock() noexcept { return lock_; }
    const ClientLock& client_lock() const noexcept { return lock_; }
    ProblemLines& problem_lines() noexcept { return problem_lines_; }
    const ProblemLines& problem_lines() const noexcept { return problem_lines_; }
    // The tabs, or their sessions, changed.
    void keep_problem_lines();
    // The files above a prompt that no tab has go: nobody sees them, and they would count, and hold an update, for ever
    // (v1.0.80 src/frame_host.cpp dropTabsNotIn). The words stay. Once the server's tabs are in the strip. Of a session that
    // no tab of this window has had they stay too: its load may still be on its way.
    void drop_files_of_no_tab();
    bool in_a_tab(std::uint64_t session) const;
    ReplyImageCache& image_cache() noexcept { return images_; }
    const ReplyImageCache& image_cache() const noexcept { return images_; }
    SoundEvents& sounds() noexcept { return sounds_; }
    // This window sent the session a prompt, or the server refused it: one of its own has no sound when it shows.
    void own_prompt_sent(std::uint64_t session_id) {
        ++shown_prompts_[session_id].own;
        prompt_notes_.sent(session_id);
    }
    void own_prompt_refused(std::uint64_t session_id) {
        auto& own = shown_prompts_[session_id].own;
        if (own != 0) --own;
    }
    // The slot of an image a reply names, as a frame that draws it asks for it: a new one is fetched on the next sync.
    const ReplyImageSlot& want_reply_image(const std::string& blob_id, std::string path, std::string alt) {
        return images_.want(blob_id, std::move(path), blob_id, std::move(alt), frame_counter_);
    }
    WidgetRenderer& renderer() noexcept { return renderer_; }
    const WidgetRenderer& renderer() const noexcept { return renderer_; }

    bool hide_mode() const noexcept { return hide_mode_.enabled; }
    void set_hide_mode(bool on) noexcept { hide_mode_.enabled = on; }
    void toggle_hide_mode() noexcept { hide_mode_.enabled = !hide_mode_.enabled; }
    void set_hide_mode_config(HideModeConfig cfg);
    HideModeConfig& hide_mode_config() noexcept { return hide_mode_; }
    const HideModeConfig& hide_mode_config() const noexcept { return hide_mode_; }
    TranscriptLayoutCache& transcript_layout_cache(std::uint64_t session_id) { return layout_caches_[session_id]; }
    void invalidate_transcript_layouts() noexcept;

    void set_session_credits_out(std::uint64_t session_id, OutOfCreditsStatus status);
    std::optional<OutOfCreditsStatus> out_of_credits_for_session(std::uint64_t session_id) const;
    std::optional<OutOfCreditsStatus> raw_credits_for_session(std::uint64_t session_id) const;
    void clear_account_credits(std::string_view account);

    KnightRiderBar& cursor_for_session(std::uint64_t session_id);
    // The prompts the person sent that the state heard does not hold yet (pressed_prompts.h): while there is one, the AI
    // is shown at work, never stopped.
    PressedPrompts& pressed_for_session(std::uint64_t session_id) { return pressed_[session_id]; }
    // The person sent a prompt, as the command `id`: at work from this press on.
    void press_prompt(std::uint64_t session_id, std::uint64_t id);
    const KnightRiderBar* find_cursor(std::uint64_t session_id) const noexcept {
        const auto it = cursors_.find(session_id);
        return it == cursors_.end() ? nullptr : &it->second;
    }
    // The nudge: the session's strip flashes, goes dark and sweeps from the left again (scanner_strip.h). Counted, so
    // that the window's state changes with each.
    void nudge_scanner(std::uint64_t session_id) { ++nudges_[session_id]; }
    std::uint64_t scanner_nudges(std::uint64_t session_id) const noexcept {
        const auto it = nudges_.find(session_id);
        return it == nudges_.end() ? 0 : it->second;
    }
    TerminalTabView& terminal_for_tab(std::uint64_t tab_id, std::uint64_t held_id = 0);
    const TerminalTabView* find_terminal_for_tab(std::uint64_t tab_id) const noexcept;
    DraftState& draft_for_session(std::uint64_t session_id);
    const std::map<std::uint64_t, DraftState>& composer_drafts() const noexcept { return drafts_; }
    std::uint64_t composer_revision() const noexcept { return composer_revision_; }
    void restore_composer_drafts(std::map<std::uint64_t, DraftState> drafts);
    TranscriptSelection& selection_for_session(std::uint64_t session_id);
    // Session menus and /name share the label supplied by the server. The caller
    // supplies its UI policy's unnamed label.
    [[nodiscard]] std::string session_menu_label(const sync::WindowSync& win, std::uint64_t session_id,
                                                  std::string_view unnamed) const;
    SessionTranscript& transcript_for_session(std::uint64_t session_id);
    const SessionTranscript* find_transcript_for_session(std::uint64_t session_id) const noexcept;
    const sync::SessionMeter* meter_for_session(std::uint64_t session_id) const noexcept;
    const sync::SessionAgentsRecord* agents_for_session(std::uint64_t session_id) const noexcept;
    const sync::SessionStatusRecord* session_status_for(std::uint64_t session_id) const noexcept;
    [[nodiscard]] std::optional<SessionStatusBanner> session_status_banner_for(std::uint64_t session_id) const;
    [[nodiscard]] std::optional<SessionStatusBanner> active_session_status_banner() const;
    [[nodiscard]] bool tab_has_error(std::uint64_t tab_id) const noexcept;
    std::string format_usage_for_session(std::uint64_t session_id) const;
    std::string format_agents_for_session(std::uint64_t session_id,
                                          const std::map<std::string, std::string>& default_efforts = {},
                                          const std::vector<std::string>& catalog_order = {}) const;
    void append_session_command_notice(std::uint64_t session_id,
                                       std::string notice_text,
                                       std::string_view harness = "antigravity");
    const std::vector<std::string>& forwarded_ai_diagnostics() const noexcept { return ai_diagnostics_; }
    const std::vector<DiagnosticBannerState>& diagnostics() const noexcept { return diagnostics_; }
    ResponsiveMetrics responsive_metrics() const noexcept;

private:
    ChromeConfig chrome_;
    FormFactor form_factor_ = FormFactor::Desktop;
    std::uint64_t painted_transcript_session_ = 0;
    float viewport_w_ = 1000.0f;
    float viewport_h_ = 780.0f;
    SafeInsets safe_;
    bool phone_in_tab_ = false;
    VoiceBarPhase voice_phase_ = VoiceBarPhase::Hidden;
    std::string find_query_;
    HideModeConfig hide_mode_;
    std::uint64_t frame_counter_ = 0;

    TabStrip tabs_;
    ClientLock lock_;
    std::unique_ptr<LockAuthenticator> auth_;
    ReplyImageCache images_;
    SoundEvents sounds_;
    struct ShownPrompts {
        std::size_t count = 0;      // the person's prompts in the session's transcript
        std::size_t own = 0;        // this window's, sent and not yet shown
        std::uint64_t heard = 0;    // the last sync_pass_ it was heard in, the link up
        std::uint64_t mark = 0;     // WindowSync::catch_up_mark then
    };
    std::map<std::uint64_t, ShownPrompts> shown_prompts_;
    void hear_transcript(const sync::WindowSync& win, std::uint64_t session_id, ShownPrompts& shown, bool news);
    std::uint64_t sync_pass_ = 1;
    WidgetRenderer renderer_;
    std::uint64_t rendered_tab_id_ = 0;
    bool chosen_since_frame_ = false;   // a tab was: chosen away from and back, too, it has its focus with the next frame
    std::uint64_t prompt_drag_tab_ = 0;
    std::uint64_t prompt_drag_session_ = 0;
    std::uint32_t prompt_drag_widget_ = kInvalidNode;

    std::vector<TabPlace> tab_places_;
    std::map<std::uint64_t, KnightRiderBar> cursors_;
    std::map<std::uint64_t, PressedPrompts> pressed_;
    std::map<std::uint64_t, std::uint64_t> nudges_;
    std::map<std::uint64_t, TerminalTabView> terminals_;
    DashboardPageAsks dashboard_page_;
    std::optional<int> text_steps_;
    std::map<std::uint64_t, DraftState> drafts_;
    std::uint64_t composer_revision_ = 0;
    std::map<std::uint64_t, TranscriptSelection> selections_;
    std::map<std::uint64_t, SessionTranscript> transcripts_;

    struct TranscriptDrag {
        std::uint64_t session_id;
        Rect content;
    };
    std::optional<TranscriptDrag> transcript_drag_;
    SessionTranscript* active_viewport_transcript() noexcept;
    std::optional<TranscriptFindBar> transcript_find_;
    TranscriptControl transcript_control_;
    PromptNotes prompt_notes_;
    SentPictures sent_pictures_;
    ProblemLines problem_lines_;
    std::uint64_t transcript_find_tab_ = 0;
    std::uint64_t transcript_find_session_ = 0;
    std::map<std::uint64_t, TranscriptLayoutCache> layout_caches_;
    std::map<std::uint64_t, OutOfCreditsStatus> session_credits_;
    std::map<std::uint64_t, sync::SessionMeter> meters_;
    std::map<std::uint64_t, sync::SessionAgentsRecord> session_agents_;
    struct SessionStatusSurface {
        sync::SessionStatusRecord record;
        SessionStatusBanner banner;
    };
    const SessionStatusBanner* status_banner_for_session(std::uint64_t session_id) const noexcept;
    const SessionStatusBanner* status_banner_for_tab(std::uint64_t tab_id) const noexcept;
    std::map<std::uint64_t, SessionStatusSurface> session_statuses_;
    struct SyncedTranscript {
        sync::TranscriptFollower follower{};
        bool held = false;
        std::size_t entries = 0;            // the committed entries that are the sealed ones', and the number after them
        std::uint64_t next_id = 1;
        std::size_t prompts = 0;            // the person's among them
        bool older = false;                 // some older ones came and are not in it yet
        std::size_t older_prompts = 0;
        std::size_t older_entries = 0;
        std::vector<std::string> older_texts{};     // the person's in them, for Up in the prompt meanwhile
        std::vector<std::uint64_t> prompt_numbers{};    // the server's number of each sealed prompt of the person's here
    };
    std::map<std::uint64_t, SyncedTranscript> synced_transcripts_;
public:
    // For a check: how many of a session's sealed entries this copy decoded.
    std::uint64_t entries_decoded(std::uint64_t session_id) const {
        const auto held = synced_transcripts_.find(session_id);
        return held == synced_transcripts_.end() ? 0 : held->second.follower.decoded();
    }
private:

    UiAction request_session_archive(const TabState& tab);
    UiAction submit_session_archive(std::uint64_t tab_id, std::uint64_t session_id, const char* event);
    QuestionOverlay archive_question(const ResponsiveMetrics& metrics) const noexcept;

    struct PendingArchive {
        std::uint64_t tab_id = 0;
        std::uint64_t session_id = 0;
        std::string title;
        std::string label;      // the session's own name, empty for one with none
        bool clear = false;    // the question said clear, rather than archive
    };
    struct PendingLogout {
        std::uint64_t tab_id = 0;
        std::uint64_t session_id = 0;
        std::string title;      // the hand-drawn fallback's line, naming the account; the card shows its email
        std::string account;    // the conversation's account, by its name
    };
    LogoutSubmitFn logout_submit_;
    std::optional<PendingLogout> pending_logout_;

    ArchiveTargetFn archive_target_;
    ArchiveSubmitFn archive_submit_;
    std::optional<PendingArchive> pending_archive_;
    bool painter_cards_ = false;
    bool help_ = false;
    bool vault_card_ = false;
    WindowPicker picker_;
    bool picker_is_here() const noexcept;
    DisconnectNotice disconnect_;
    std::string link_refusal_;


    struct PromptQueue {
        store::Bytes raw;
        std::vector<std::string> prompts;
    };
    struct SlashSubmission {
        std::uint64_t position;
        std::string text;
        std::string echo;       // what the conversation shows for it, in its place
    };
    std::map<std::uint64_t, PromptQueue> prompt_queues_;
    std::map<std::uint64_t, std::vector<SlashSubmission>> slash_submissions_;

    PromptHistory prompt_recall_;
    PromptHistory::Place prompt_place() const;
    std::uint64_t composing_session_ = 0;
    std::size_t composing_caret_ = 0;
    std::string composing_text_;

    bool route_prompt_history(const KeyEvent& ev);
    void refresh_secret_overlay();
    void restore_composer_focus();
    void sync_active_draft_to_tree(WidgetTree& tree) const;

    void layout_session_menu(const ResponsiveMetrics& metrics, const sync::WindowSync* replica,
                             std::string_view unnamed);
    const SessionMenuRow* session_menu_row_at(float px, float py) const noexcept;
    UiAction click_native_tab(float px, float py, double now_sec);

    StripLayout rendered_tab_strip_;
    bool native_tab_strip_drawn_ = false;
    bool tab_header_shown_ = false;

    sync::LinkPhase session_menu_link_phase_ = sync::LinkPhase::Connected;
    std::uint64_t session_menu_heard_ms_ago_ = 0;
    SessionMenuOverlay session_menu_overlay_;
    std::uint64_t rendered_menu_tab_ = 0;
    bool menus_painted_ = false;
    std::uint64_t archive_lit_ = 0;
    std::uint64_t pressed_menu_session_ = 0;
    std::map<std::uint64_t, TabMenuKind> tab_menus_;
    std::map<std::uint64_t, std::vector<std::uint64_t>> tab_sessions_;
    std::unordered_set<std::uint64_t> had_in_tab_;      // the sessions a tab of this window has had (drop_files_of_no_tab)
    std::map<std::uint64_t, std::uint64_t> pending_sessions_;

    WidgetTree live_tree_;
    WidgetTree overlay_tree_;
    SecretDialogController secrets_;
    SecretDialogController::SaveSecretFn secret_save_fn_;
    std::uint32_t secret_modal_id_ = kInvalidNode;
    std::uint32_t secret_pill_id_ = kInvalidNode;
    std::uint32_t pre_secret_focus_id_ = kInvalidNode;
    std::vector<DiagnosticBannerState> diagnostics_;
    std::vector<std::string> ai_diagnostics_;
};

}  // namespace nexus::app::window
