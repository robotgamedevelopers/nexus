#include "window_shell.h"
#include "draft_edit.h"
#include "prompt_outbox.h"

#include <cmath>
#include <cstring>

#include <algorithm>
#include <iterator>
#include <unordered_set>
#include <utility>

namespace nexus::app::window {

namespace {
inline constexpr std::uint32_t kHandoverMagic = 0x3148574Eu;  // "NWH1"
inline constexpr std::uint16_t kHandoverVersion = 7u;

std::uint32_t float_to_bits(float v) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

float bits_to_float(std::uint32_t bits) noexcept {
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return std::isfinite(v) ? v : 0.0f;
}

bool is_default_blank_cell(const TerminalCell& c) noexcept {
    return c.ch == ' ' && c.fg == 0xF3F3F3FFu && c.bg == 0x0C0F13FFu && !c.bold;
}

void write_term_rows(store::Writer& w, const std::vector<std::vector<TerminalCell>>& rows) {
    w.u32(static_cast<std::uint32_t>(rows.size()));
    for (const auto& row : rows) {
        std::size_t trimmed = row.size();
        while (trimmed > 0 && is_default_blank_cell(row[trimmed - 1])) {
            --trimmed;
        }
        w.u32(static_cast<std::uint32_t>(trimmed));
        for (std::size_t i = 0; i < trimmed; ++i) {
            w.u8(static_cast<std::uint8_t>(row[i].ch));
            w.u32(row[i].fg);
            w.u32(row[i].bg);
            w.u8(row[i].bold ? 1u : 0u);
        }
    }
}

bool read_term_rows(store::Reader& r,
                    std::size_t max_rows,
                    std::size_t max_cols,
                    std::vector<std::vector<TerminalCell>>& out_rows) {
    const std::uint32_t cnt = r.u32();
    if (!r.ok() || cnt > max_rows) return false;
    out_rows.clear();
    out_rows.reserve(cnt);
    for (std::uint32_t ri = 0; ri < cnt; ++ri) {
        const std::uint32_t ccnt = r.u32();
        if (!r.ok() || ccnt > max_cols) return false;
        std::vector<TerminalCell> row;
        row.reserve(ccnt);
        for (std::uint32_t ci = 0; ci < ccnt; ++ci) {
            TerminalCell c;
            c.ch = static_cast<char>(r.u8());
            c.fg = r.u32();
            c.bg = r.u32();
            c.bold = r.u8() != 0;
            if (!r.ok()) return false;
            row.push_back(c);
        }
        out_rows.push_back(std::move(row));
    }
    return r.ok();
}
}  // namespace

store::Bytes encode_window_handover(const WindowHandoverState& st) {
    store::Writer w;
    const bool has_held = std::any_of(st.session_drafts.begin(), st.session_drafts.end(),
                                      [](const auto& kv) { return !kv.second.held_text.empty(); });
    const bool has_text_quotes = std::any_of(st.session_drafts.begin(), st.session_drafts.end(),
        [](const auto& draft) { return !draft.second.quoted_text_blocks.empty(); });
    w.u32(kHandoverMagic);
    w.u16(has_held ? kHandoverVersion : (has_text_quotes ? 6u : 5u));
    w.u8(st.lock_enabled ? 1 : 0);
    w.u8(st.locked ? 1 : 0);
    w.u64(st.active_tab_id);
    w.u8(st.phone_in_tab ? 1 : 0);
    w.u8(static_cast<std::uint8_t>(st.voice_phase));
    w.str(st.find_query);

    auto write_tab = [&](const TabState& t) {
        w.u64(t.tab_id);
        w.u64(t.session_id);
        w.u8(static_cast<std::uint8_t>(t.group));
        w.str(t.title);
        w.u32(t.working_agents);
        w.u32(t.unread_count);
        w.u8(t.closable ? 1 : 0);
        w.u32(static_cast<std::uint32_t>(std::max(0, static_cast<int>(std::lround(t.scroll_y * 100.0f)))));
        w.str(t.draft_text);
        w.u64(t.selection_start);
        w.u64(t.selection_end);
        w.u8(t.ai_opened_secondary ? 1 : 0);
        w.u8(t.auto_close_on_turn_end ? 1 : 0);
        w.str(t.brief);
    };

    w.u32(static_cast<std::uint32_t>(st.tabs.size()));
    for (const TabState& t : st.tabs) write_tab(t);

    w.u32(static_cast<std::uint32_t>(st.closed_tabs.size()));
    for (const TabState& t : st.closed_tabs) write_tab(t);

    w.u32(static_cast<std::uint32_t>(st.session_drafts.size()));
    for (const auto& kv : st.session_drafts) {
        w.u64(kv.first);
        w.str(kv.second.text);
        if (has_held) w.str(kv.second.held_text);
        w.u64(kv.second.caret);
        w.u64(kv.second.selection_anchor);
        w.u32(static_cast<std::uint32_t>(kv.second.quoted_images.size()));
        for (const QuotedImageRef& img : kv.second.quoted_images) {
            w.str(img.path);
            w.str(img.blob_id);
            w.str(img.alt);
            w.u8(static_cast<std::uint8_t>(img.header.format));
            w.u32(img.header.width_px);
            w.u32(img.header.height_px);
            w.bytes(store::ByteSpan(img.original_bytes));
        }
        if (has_text_quotes || has_held) {
            w.u32(static_cast<std::uint32_t>(kv.second.quoted_text_blocks.size()));
            for (const auto& quote : kv.second.quoted_text_blocks) w.str(quote);
        }
    }

    w.u32(static_cast<std::uint32_t>(st.session_selections.size()));
    for (const auto& kv : st.session_selections) {
        w.u64(kv.first);
        w.u8(kv.second.active ? 1 : 0);
        w.u64(kv.second.start_block);
        w.u64(kv.second.start_char);
        w.u64(kv.second.end_block);
        w.u64(kv.second.end_char);
    }

    // Version 2: hide_mode + terminal tab views (scrollback/grid/cursor/cwd/selection) + session transcripts.
    w.u8(st.hide_mode ? 1 : 0);

    w.u32(static_cast<std::uint32_t>(st.terminals.size()));
    for (const TerminalHandoverState& term : st.terminals) {
        w.u64(term.tab_id);
        w.u64(term.held_id);
        w.u32(static_cast<std::uint32_t>(term.cols));
        w.u32(static_cast<std::uint32_t>(term.rows));
        w.u32(static_cast<std::uint32_t>(term.cur_row));
        w.u32(static_cast<std::uint32_t>(term.cur_col));
        w.u32(term.cur_fg);
        w.u32(term.cur_bg);
        w.u8(term.cur_bold ? 1u : 0u);
        w.str(term.title);
        w.str(term.cwd);
        w.u8(term.has_problem ? 1u : 0u);
        w.str(term.problem_text);
        w.u32(float_to_bits(term.scroll_offset));
        w.u8(term.selection.active ? 1u : 0u);
        w.u64(term.selection.start_line);
        w.u64(term.selection.start_col);
        w.u64(term.selection.end_line);
        w.u64(term.selection.end_col);
        write_term_rows(w, term.scrollback);
        write_term_rows(w, term.grid);
        w.u8(static_cast<std::uint8_t>(term.parse_state));
        w.str(term.csi_buf);
        w.str(term.osc_buf);
    }

    w.u32(static_cast<std::uint32_t>(st.session_transcripts.size()));
    for (const auto& kv : st.session_transcripts) {
        const TranscriptHandoverState& tr = kv.second;
        w.u64(kv.first);
        w.u64(tr.next_id);
        w.u64(tr.open_turn_id);
        w.u64(tr.streaming_entry_id);
        w.u8(tr.next_chunk_continues ? 1u : 0u);
        w.str(tr.streaming_text);
        w.u32(float_to_bits(tr.scroll_y));
        w.u8(static_cast<std::uint8_t>((tr.following_latest ? 1u : 0u) | (tr.unread_tail ? 2u : 0u)));
        w.u32(static_cast<std::uint32_t>(tr.entries.size()));
        for (const TranscriptEntry& e : tr.entries) {
            w.u64(e.entry_id);
            w.u8(static_cast<std::uint8_t>(e.kind));
            std::uint8_t flags = 0;
            if (e.closed) flags |= 1u << 0;
            if (e.continues) flags |= 1u << 1;
            if (e.answer) flags |= 1u << 2;
            if (e.from_person) flags |= 1u << 3;
            if (e.peer) flags |= 1u << 4;
            if (e.compaction) flags |= 1u << 5;
            w.u8(flags);
            w.str(e.text);
        }
    }

    w.u32(static_cast<std::uint32_t>(st.session_credits.size()));
    for (const auto& kv : st.session_credits) {
        w.u64(kv.first);
        w.u8(kv.second.out ? 1u : 0u);
        w.u64(kv.second.reset_at);
        w.str(kv.second.account);
    }

    const std::uint32_t crc = store::crc32c(store::ByteSpan(w.out()));
    w.u32(crc);
    return w.take();
}

Status decode_window_handover(store::ByteSpan data, WindowHandoverState& out) {
    if (data.size() < 8) return Status::refused("window handover too short");
    const std::size_t payload_len = data.size() - 4;
    const std::uint32_t expected_crc = store::get_u32(data.data() + payload_len);
    const std::uint32_t actual_crc = store::crc32c(data.subspan(0, payload_len));
    if (expected_crc != actual_crc) return Status::failed("window handover CRC32C mismatch");

    store::Reader r(data.subspan(0, payload_len));
    if (r.u32() != kHandoverMagic) return Status::refused("window handover bad magic");
    const std::uint16_t version = r.u16();
    if (version < 1u || version > kHandoverVersion) {
        return Status::refused("window handover unsupported version");
    }

    WindowHandoverState st;
    st.lock_enabled = r.u8() != 0;
    st.locked = r.u8() != 0;
    st.active_tab_id = r.u64();
    st.phone_in_tab = r.u8() != 0;
    const std::uint8_t vp = r.u8();
    st.voice_phase = vp <= static_cast<std::uint8_t>(VoiceBarPhase::Trouble)
                         ? static_cast<VoiceBarPhase>(vp)
                         : VoiceBarPhase::Hidden;
    st.find_query = r.str();

    auto read_tab = [&](TabState& t) -> bool {
        t.tab_id = r.u64();
        t.session_id = r.u64();
        const std::uint8_t g = r.u8();
        if (g > static_cast<std::uint8_t>(TabGroup::Terminal)) return false;
        t.group = static_cast<TabGroup>(g);
        t.title = r.str();
        t.working_agents = r.u32();
        t.unread_count = r.u32();
        t.closable = r.u8() != 0;
        t.scroll_y = static_cast<float>(r.u32()) / 100.0f;
        t.draft_text = r.str();
        t.selection_start = static_cast<std::size_t>(r.u64());
        t.selection_end = static_cast<std::size_t>(r.u64());
        t.ai_opened_secondary = r.u8() != 0;
        t.auto_close_on_turn_end = r.u8() != 0;
        t.brief = r.str();
        return r.ok();
    };

    const std::uint32_t tab_cnt = r.u32();
    if (!r.ok() || tab_cnt > 1024) return Status::refused("window handover invalid tab count");
    st.tabs.reserve(tab_cnt);
    for (std::uint32_t i = 0; i < tab_cnt; ++i) {
        TabState t;
        if (!read_tab(t)) return Status::refused("window handover corrupt tab entry");
        st.tabs.push_back(std::move(t));
    }

    const std::uint32_t closed_cnt = r.u32();
    if (!r.ok() || closed_cnt > 1024) return Status::refused("window handover invalid closed count");
    st.closed_tabs.reserve(closed_cnt);
    for (std::uint32_t i = 0; i < closed_cnt; ++i) {
        TabState t;
        if (!read_tab(t)) return Status::refused("window handover corrupt closed entry");
        st.closed_tabs.push_back(std::move(t));
    }

    const std::uint32_t draft_cnt = r.u32();
    if (!r.ok() || draft_cnt > 4096) return Status::refused("window handover invalid draft count");
    for (std::uint32_t i = 0; i < draft_cnt; ++i) {
        const std::uint64_t sid = r.u64();
        DraftState d;
        d.text = r.str();
        if (version >= 7u) d.held_text = r.str();
        d.caret = static_cast<std::size_t>(r.u64());
        d.selection_anchor = static_cast<std::size_t>(r.u64());
        const std::uint32_t qcnt = r.u32();
        if (!r.ok() || qcnt > 128) return Status::refused("window handover invalid quote count");
        for (std::uint32_t q = 0; q < qcnt; ++q) {
            QuotedImageRef img;
            img.path = r.str();
            img.blob_id = r.str();
            img.alt = r.str();
            const std::uint8_t fmt = r.u8();
            img.header.format = fmt <= static_cast<std::uint8_t>(ImageFormat::Webp)
                                    ? static_cast<ImageFormat>(fmt)
                                    : ImageFormat::Unknown;
            img.header.width_px = r.u32();
            img.header.height_px = r.u32();
            img.original_bytes = r.bytes();
            d.quoted_images.push_back(std::move(img));
        }
        if (version >= 6u) {
            const auto text_count = r.u32();
            if (!r.ok() || text_count > r.remaining() / 4u) {
                return Status::refused("window handover invalid text quote count");
            }
            for (std::uint32_t q = 0; q < text_count && r.ok(); ++q) {
                d.quoted_text_blocks.push_back(r.str());
            }
        }
        st.session_drafts[sid] = std::move(d);
    }

    const std::uint32_t sel_cnt = r.u32();
    if (!r.ok() || sel_cnt > 4096) return Status::refused("window handover invalid selection count");
    for (std::uint32_t i = 0; i < sel_cnt; ++i) {
        const std::uint64_t sid = r.u64();
        TranscriptSelection sel;
        sel.active = r.u8() != 0;
        sel.start_block = static_cast<std::size_t>(r.u64());
        sel.start_char = static_cast<std::size_t>(r.u64());
        sel.end_block = static_cast<std::size_t>(r.u64());
        sel.end_char = static_cast<std::size_t>(r.u64());
        st.session_selections[sid] = sel;
    }

    if (version >= 2u) {
        st.hide_mode = r.u8() != 0;

        const std::uint32_t term_cnt = r.u32();
        if (!r.ok() || term_cnt > 1024u) return Status::refused("window handover invalid terminal count");
        st.terminals.reserve(term_cnt);
        for (std::uint32_t i = 0; i < term_cnt; ++i) {
            TerminalHandoverState term;
            term.tab_id = r.u64();
            term.held_id = r.u64();
            term.cols = r.u32();
            term.rows = r.u32();
            if (!r.ok() || term.cols == 0 || term.cols > 1024u || term.rows == 0 || term.rows > 1024u) {
                return Status::refused("window handover invalid terminal geometry");
            }
            term.cur_row = r.u32();
            term.cur_col = r.u32();
            if (term.cur_row >= term.rows || term.cur_col >= term.cols) {
                return Status::refused("window handover invalid terminal cursor");
            }
            term.cur_fg = r.u32();
            term.cur_bg = r.u32();
            term.cur_bold = r.u8() != 0;
            term.title = r.str();
            term.cwd = r.str();
            term.has_problem = r.u8() != 0;
            term.problem_text = r.str();
            term.scroll_offset = bits_to_float(r.u32());
            term.selection.active = r.u8() != 0;
            term.selection.start_line = static_cast<std::size_t>(r.u64());
            term.selection.start_col = static_cast<std::size_t>(r.u64());
            term.selection.end_line = static_cast<std::size_t>(r.u64());
            term.selection.end_col = static_cast<std::size_t>(r.u64());
            if (!read_term_rows(r, 4096u, term.cols, term.scrollback)) {
                return Status::refused("window handover invalid terminal scrollback");
            }
            if (!read_term_rows(r, term.rows, term.cols, term.grid)) {
                return Status::refused("window handover invalid terminal grid");
            }
            if (version >= 3u) {
                const std::uint8_t ps = r.u8();
                if (!r.ok() || ps > static_cast<std::uint8_t>(TerminalParseState::Osc)) {
                    return Status::refused("window handover invalid terminal parser state");
                }
                term.parse_state = static_cast<TerminalParseState>(ps);
                term.csi_buf = r.str();
                term.osc_buf = r.str();
                if (!r.ok() || term.csi_buf.size() > 65536u || term.osc_buf.size() > 65536u) {
                    return Status::refused("window handover invalid terminal parser buffer");
                }
            }
            st.terminals.push_back(std::move(term));
        }

        const std::uint32_t tr_cnt = r.u32();
        if (!r.ok() || tr_cnt > 4096u) return Status::refused("window handover invalid transcript count");
        for (std::uint32_t i = 0; i < tr_cnt; ++i) {
            const std::uint64_t sid = r.u64();
            TranscriptHandoverState tr;
            tr.next_id = r.u64();
            tr.open_turn_id = r.u64();
            tr.streaming_entry_id = r.u64();
            tr.next_chunk_continues = r.u8() != 0;
            tr.streaming_text = r.str();
            tr.scroll_y = bits_to_float(r.u32());
            if (version >= 5u) {
                const std::uint8_t flags = r.u8();
                tr.following_latest = (flags & 1u) != 0;
                tr.unread_tail = (flags & 2u) != 0;
            } else {
                tr.following_latest = tr.scroll_y <= 0.0f;
            }
            const std::uint32_t entry_cnt = r.u32();
            if (!r.ok() || entry_cnt > 1000000u) return Status::refused("window handover invalid entry count");
            tr.entries.reserve(entry_cnt);
            for (std::uint32_t ei = 0; ei < entry_cnt; ++ei) {
                TranscriptEntry e;
                e.entry_id = r.u64();
                const std::uint8_t kind_raw = r.u8();
                if (kind_raw > static_cast<std::uint8_t>(TranscriptEntryKind::Bus)) {
                    return Status::refused("window handover invalid transcript entry kind");
                }
                e.kind = static_cast<TranscriptEntryKind>(kind_raw);
                const std::uint8_t flags = r.u8();
                e.closed = (flags & (1u << 0)) != 0;
                e.continues = (flags & (1u << 1)) != 0;
                e.answer = (flags & (1u << 2)) != 0;
                e.from_person = (flags & (1u << 3)) != 0;
                e.peer = (flags & (1u << 4)) != 0;
                e.compaction = (flags & (1u << 5)) != 0;
                e.text = r.str();
                if (!r.ok()) return Status::refused("window handover corrupt transcript entry");
                tr.entries.push_back(std::move(e));
            }
            st.session_transcripts[sid] = std::move(tr);
        }
        if (version >= 4u) {
            const std::uint32_t cr_cnt = r.u32();
            if (!r.ok() || cr_cnt > 4096u) return Status::refused("window handover invalid credits count");
            for (std::uint32_t i = 0; i < cr_cnt && r.ok(); ++i) {
                const std::uint64_t sid = r.u64();
                OutOfCreditsStatus cr;
                cr.out = r.u8() != 0;
                cr.reset_at = r.u64();
                cr.account = r.str();
                if (!r.ok()) return Status::refused("window handover corrupt credits status");
                st.session_credits[sid] = std::move(cr);
            }
        }
    }

    if (!r.ok() || !r.done()) return Status::refused("window handover trailing or truncated bytes");
    out = std::move(st);
    return Status::ok();
}

WindowShell::WindowShell(ChromeConfig chrome,
                         PlatformAuthKind auth_kind,
                         double lock_idle_sec,
                         bool lock_enabled)
    : chrome_(std::move(chrome)),
      lock_(lock_idle_sec, lock_enabled),
      auth_(make_platform_authenticator(auth_kind)) {}

void WindowShell::set_authenticator(std::unique_ptr<LockAuthenticator> auth) {
    if (auth) auth_ = std::move(auth);
}

void WindowShell::set_viewport(FormFactor ff, float width_pt, float height_pt, SafeInsets safe, bool phone_in_tab) {
    painted_transcript_session_ = 0;
    if (form_factor_ != ff || viewport_w_ != width_pt || viewport_h_ != height_pt ||
        safe_.top != safe.top || safe_.left != safe.left ||
        safe_.right != safe.right || safe_.bottom != safe.bottom || phone_in_tab_ != phone_in_tab) {
        cancel_transcript_drag();
    }
    form_factor_ = ff;
    viewport_w_ = width_pt;
    viewport_h_ = height_pt;
    safe_ = safe;
    phone_in_tab_ = phone_in_tab;
    const ResponsiveMetrics metrics = responsive_metrics();
    for (auto& kv : cursors_) {
        kv.second.set_layout_policy(metrics.scanner_share_percent, metrics.person_bubble_max_percent);
        kv.second.set_row_width(metrics.panel_width, metrics.zoom_k);
    }
}

void WindowShell::set_voice_bar_phase(VoiceBarPhase phase) noexcept { voice_phase_ = phase; }

Status WindowShell::apply_chrome_config(const ChromeConfig& cfg) {
    Status s = tabs_.validate_config(cfg);
    if (!s.is_ok()) return s;
    chrome_ = cfg;
    return Status::ok();
}

Status WindowShell::open_tab(TabState tab) {
    const std::uint64_t tid = tab.tab_id;
    const std::uint64_t sid = tab.session_id;
    const TabGroup grp = tab.group;
    Status s = tabs_.add_tab(std::move(tab));
    if (!s.is_ok()) return s;
    if (grp == TabGroup::Terminal) {
        (void)terminal_for_tab(tid, sid);
    } else if (grp == TabGroup::Ai && sid != 0) {
        (void)cursor_for_session(sid);
    }
    return Status::ok();
}

Status WindowShell::open_ai_named_session(std::uint64_t tab_id,
                                          std::uint64_t session_id,
                                          std::string name,
                                          std::string brief) {
    Status s = tabs_.open_ai_named_session(tab_id, session_id, std::move(name), std::move(brief));
    if (!s.is_ok()) return s;
    (void)cursor_for_session(session_id);
    sync_transcript_find();
    return Status::ok();
}

void WindowShell::on_ai_turn_finished(std::uint64_t session_id) {
    if (session_id == 0) return;
    auto it = cursors_.find(session_id);
    if (it != cursors_.end()) {
        it->second.clear_optimistic_send();
        it->second.apply_sync_cursor(sync::with_credits(sync::CursorState::Idle,
            raw_credits_for_session(session_id).has_value()), 0, true);
    }
    for (const TabState& t : tabs_.tabs()) {
        if (t.session_id == session_id) {
            (void)tabs_.set_tab_activity(t.tab_id, 0u, t.unread_count);
        }
    }
}

void WindowShell::set_secret_save_handler(SecretDialogController::SaveSecretFn fn) {
    secret_save_fn_ = std::move(fn);
}

void WindowShell::refresh_secret_overlay() {
    if (!secrets_.is_open()) {
        secret_modal_id_ = kInvalidNode;
        secret_pill_id_ = kInvalidNode;
        overlay_tree_.clear();
        return;
    }
    if (pending_archive_ && pending_archive_->tab_id == secrets_.card().tab_id) pending_archive_.reset();
    if ((secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id()) &&
        (active_tab_menu() == TabMenuKind::SessionMenu || account_menu_active() || session_loader_open())) {
        close_tab_menu();
    }
    overlay_tree_ = live_tree_;
    if (overlay_tree_.root() == kInvalidNode) {
        WidgetNode root_node;
        root_node.kind = WidgetKind::Column;
        (void)overlay_tree_.add_node(std::move(root_node));
    }
    secrets_.append_to_tree(overlay_tree_, overlay_tree_.root(), &secret_modal_id_, &secret_pill_id_);
    renderer_.set_active_modal_id(secret_modal_id_);
    if (secret_pill_id_ != kInvalidNode) {
        renderer_.set_focused_widget_id(secret_pill_id_);
    }
}

void WindowShell::restore_composer_focus() {
    secret_modal_id_ = kInvalidNode;
    secret_pill_id_ = kInvalidNode;
    overlay_tree_.clear();
    renderer_.set_active_modal_id(kInvalidNode);
    if (renderer_.prompt_widget_id() != kInvalidNode) {
        renderer_.set_focused_widget_id(renderer_.prompt_widget_id());
        return;
    }
    for (const WidgetNode& n : live_tree_.nodes()) {
        if (n.kind == WidgetKind::Composer && n.visible && n.enabled) {
            renderer_.set_focused_widget_id(n.id);
            return;
        }
    }
    if (pre_secret_focus_id_ != kInvalidNode) {
        renderer_.set_focused_widget_id(pre_secret_focus_id_);
    }
}

Status WindowShell::open_secret_prompt(std::uint64_t tab_id,
                                       std::string ai_name,
                                       std::string account,
                                       std::string key_name) {
    if (tabs_.find_tab(tab_id) == nullptr) {
        return Status::not_found("unknown tab_id for secret prompt");
    }
    if (!secrets_.is_open()) {
        pre_secret_focus_id_ = renderer_.focused_widget_id();
    }
    Status s = secrets_.open_user_prompt(tab_id, std::move(ai_name), std::move(account), std::move(key_name));
    if (!s.is_ok()) return s;
    refresh_secret_overlay();
    return Status::ok();
}

Status WindowShell::open_ai_vault_prompt(std::uint64_t tab_id,
                                         std::string ai_name,
                                         std::string account,
                                         std::string key_name,
                                         std::string request_id) {
    const TabState* tab = tabs_.find_tab(tab_id);
    if (tab == nullptr) return Status::not_found("unknown tab_id for AI vault prompt");
    if (tab->group != TabGroup::Ai) return Status::refused("AI vault prompt requires an AI tab");
    if (!secrets_.is_open()) {
        pre_secret_focus_id_ = renderer_.focused_widget_id();
    }
    Status s = secrets_.open_ai_vault_prompt(
        tab_id, std::move(ai_name), std::move(account), std::move(key_name), std::move(request_id));
    if (!s.is_ok()) return s;
    refresh_secret_overlay();
    return Status::ok();
}

Status WindowShell::paste_into_secret_dialog(std::string_view text) {
    Status s = secrets_.paste(text);
    if (!s.is_ok()) return s;
    refresh_secret_overlay();
    return Status::ok();
}

SecretPromptOutcome WindowShell::submit_secret_dialog(const SecretDialogController::SaveSecretFn& save_fn) {
    const auto& fn = save_fn ? save_fn : secret_save_fn_;
    const SecretPromptOutcome out = secrets_.press_enter(fn);
    if (out == SecretPromptOutcome::Stored) {
        restore_composer_focus();
    } else if (secrets_.is_open()) {
        refresh_secret_overlay();
    }
    return out;
}

SecretResultNotice WindowShell::cancel_secret_dialog(bool refused) {
    SecretResultNotice notice = secrets_.cancel(refused);
    restore_composer_focus();
    return notice;
}

Status WindowShell::open_tab_menu(std::uint64_t tab_id, TabMenuKind kind) {
    if (tab_id == tabs_.active_tab_id()) cancel_prompt_selection();
    if (tabs_.find_tab(tab_id) == nullptr) {
        return Status::not_found("unknown tab_id for tab menu");
    }
    if (kind == TabMenuKind::None) {
        close_tab_menu(tab_id);
        return Status::ok();
    }
    if (session_loader_ && session_loader_->tab_id == tab_id) session_loader_.reset();
    if (account_menu_ && account_menu_->tab_id == tab_id) account_menu_.reset();
    if (kind != tab_menu_for(tab_id) && rendered_menu_tab_ == tab_id) {
        rendered_menu_tab_ = 0;
        cancel_session_menu_pointer();
    }
    if (kind != TabMenuKind::SessionMenu) pending_sessions_.erase(tab_id);
    if (tab_id == tabs_.active_tab_id()) {
        if (kind != TabMenuKind::SessionMenu) session_menu_origin_.reset();
        else if (!session_menu_origin_) {
            session_menu_origin_ = SessionMenuOrigin{tab_id, tabs_.active_tab()->session_id};
        }
    }
    tab_menus_[tab_id] = kind;
    if (tab_id == tabs_.active_tab_id()) {
        renderer_.set_active_menu_open(true);
    }
    return Status::ok();
}

void WindowShell::close_tab_menu(std::uint64_t tab_id) noexcept {
    const std::uint64_t target = (tab_id == 0) ? tabs_.active_tab_id() : tab_id;
    if (target == tabs_.active_tab_id()) session_menu_origin_.reset();
    if (session_loader_ && session_loader_->tab_id == target) session_loader_.reset();
    if (account_menu_ && account_menu_->tab_id == target) account_menu_.reset();
    tab_menus_.erase(target);
    pending_sessions_.erase(target);
    if (target == rendered_menu_tab_) rendered_menu_tab_ = 0;
    if (target == tabs_.active_tab_id()) {
        cancel_session_menu_pointer();
        renderer_.set_active_menu_open(false);
        if (!secrets_.is_open()) {
            restore_composer_focus();
        }
    }
}

TabMenuKind WindowShell::tab_menu_for(std::uint64_t tab_id) const noexcept {
    const auto it = tab_menus_.find(tab_id);
    return it == tab_menus_.end() ? TabMenuKind::None : it->second;
}

TabMenuKind WindowShell::active_tab_menu() const noexcept {
    return tab_menu_for(tabs_.active_tab_id());
}

void WindowShell::set_session_archive_handlers(ArchiveTargetFn target, ArchiveSubmitFn submit) {
    pending_archive_.reset();
    archive_target_ = std::move(target);
    archive_submit_ = std::move(submit);
}

bool WindowShell::archive_question_open() const noexcept {
    return lock_.draws_content() && pending_archive_ && pending_archive_->tab_id == tabs_.active_tab_id();
}

QuestionOverlay WindowShell::archive_question(const ResponsiveMetrics& metrics) const noexcept {
    const float w = std::clamp(metrics.viewport_w - 24.0f, 1.0f, 440.0f);
    const float h = std::clamp(metrics.viewport_h - 24.0f, 1.0f, 56.0f);
    return QuestionOverlay{pending_archive_->title,
                           Rect{(metrics.viewport_w - w) * 0.5f, (metrics.viewport_h - h) * 0.5f, w, h}};
}

UiAction WindowShell::submit_session_archive(std::uint64_t tab_id, std::uint64_t session_id,
                                             CueSlot cue, double now_sec) {
    if (!archive_submit_(tab_id, session_id)) return {};
    (void)audio_.play(cue, lock_.draws_content(), now_sec);
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "archive_session", 0};
}

UiAction WindowShell::request_session_archive(const TabState& tab, double now_sec) {
    if (!archive_target_ || !archive_submit_) return {};
    const auto target = archive_target_(tab.tab_id, 0);
    close_tab_menu(tab.tab_id);
    if (!target || target->session_id == 0) return {};

    const auto draft = drafts_.find(target->session_id);
    const bool shown_dirty = tab.session_id == target->session_id &&
                             (tab.dirty || !tab.draft_text.empty());
    if (!target->dirty && !shown_dirty && (draft == drafts_.end() || (draft->second.text.empty() && draft->second.held_text.empty()))) {
        return submit_session_archive(tab.tab_id, target->session_id, CueSlot::Close, now_sec);
    }

    pending_archive_ = PendingArchive{tab.tab_id, target->session_id,
                                     "Archive " + (target->label.empty() ? "new session" : target->label) + "?"};
    (void)audio_.play(CueSlot::Open, lock_.draws_content(), now_sec);
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "ask_archive_session", 0};
}

void WindowShell::show_help(std::vector<HelpRow> rows) {
    if (rows.empty() || !lock_.draws_content() || is_prompt_suppressed()) return;
    cancel_prompt_selection();
    cancel_transcript_drag();
    clear_composing_text();
    help_.emplace().rows = std::move(rows);
}

void WindowShell::scroll_help(float delta) noexcept {
    if (help_ && std::isfinite(delta))
        help_->scroll = std::clamp(help_->scroll + delta, 0.0f, help_->limit);
}

bool WindowShell::is_prompt_suppressed() const noexcept {
    if (help_ || archive_question_open()) return true;
    if (active_tab_menu() != TabMenuKind::None) return true;
    if (secrets_.is_open() && (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id())) {
        return true;
    }
    const WidgetTree& active_tree = (secrets_.is_open() && secrets_.card().tab_id == tabs_.active_tab_id())
                                        ? overlay_tree_
                                        : live_tree_;
    return renderer_.has_open_menu_or_popup(active_tree);
}

void WindowShell::sync_active_draft_to_tree(WidgetTree& tree) const {
    const TabState* active = tabs_.find_tab(tabs_.active_tab_id());
    const std::uint64_t active_sid = (active != nullptr) ? active->session_id : 0;
    auto& nodes = tree.nodes_mut();
    for (WidgetNode& n : nodes) {
        if (n.kind != WidgetKind::Composer) continue;
        const std::uint64_t sid = (n.session_id != 0) ? n.session_id : active_sid;
        const auto dit = drafts_.find(sid);
        if (dit == drafts_.end()) {
            // An unbound composer follows the active AI session, even when its draft is still empty.
            if (n.session_id == 0 && active != nullptr && tab_sessions(active->tab_id) != nullptr) {
                n.text.clear();
                n.caret_offset = 0;
                n.selection_anchor = 0;
            }
            continue;
        }
        const auto& draft = dit->second;
        if (n.text != draft.text) n.text = draft.text;
        n.caret_offset = draft.caret;
        n.selection_anchor = draft.selection_anchor;
        const bool composing = !composing_text_.empty() && sid == composing_session_ &&
                               n.id == renderer_.focused_widget_id();
        const std::string_view text = draft.text;
        if (composing) {
            const auto start = draft_edit::boundary(text, std::min(n.caret_offset, n.selection_anchor));
            const auto end = draft_edit::boundary(text, std::max(n.caret_offset, n.selection_anchor));
            n.text.replace(start, end - start, composing_text_);
            n.selection_anchor = n.caret_offset = draft_edit::boundary(n.text, start + composing_caret_);
        }
    }
}

Status WindowShell::select_tab(std::uint64_t tab_id, double now_sec) {
    cancel_prompt_selection();
    const std::uint64_t previous = tabs_.active_tab_id();
    if (tabs_.active_tab_id() != tab_id) cancel_transcript_drag();
    Status s = tabs_.select_tab(tab_id);
    if (!s.is_ok()) return s;
    clear_composing_text();
    end_prompt_history();
    if (pending_archive_ && pending_archive_->tab_id != tab_id) pending_archive_.reset();
    if (previous != tab_id) {
        if (tab_menu_for(previous) == TabMenuKind::SessionMenu ||
            (session_loader_ && session_loader_->tab_id == previous) ||
            (account_menu_ && account_menu_->tab_id == previous)) close_tab_menu(previous);
        session_menu_origin_.reset();
        if (active_tab_menu() == TabMenuKind::SessionMenu) {
            session_menu_origin_ = SessionMenuOrigin{tab_id, tabs_.active_tab()->session_id};
        }
    }
    if (previous != tab_id && renderer_.prompt_widget_id() != kInvalidNode) {
        renderer_.set_focused_widget_id(kInvalidNode);
    }
    sync_transcript_find();
    (void)audio_.play(CueSlot::Tab, lock_.draws_content(), now_sec);
    return Status::ok();
}

bool WindowShell::show_notification_session(std::uint64_t session_id, double now_sec) {
    if (session_id == 0) return false;
    // Prefer an already displayed session, including a secondary tab, before
    // switching another tab whose roster happens to include the same session.
    for (const auto& tab : tabs_.tabs()) {
        if (tab.group == TabGroup::Ai && tab.session_id == session_id)
            return select_tab(tab.tab_id, now_sec).is_ok();
    }
    for (const auto& tab : tabs_.tabs()) {
        if (tab.group != TabGroup::Ai) continue;
        const auto id = tab.tab_id;
        if (select_session(id, session_id, now_sec).is_ok())
            return select_tab(id, now_sec).is_ok();
    }
    return false;
}

std::uint64_t WindowShell::attention_view(bool overlay_visible, bool has_keyboard) const noexcept {
    if (!overlay_visible || !has_keyboard || !lock_.draws_content()) return 0;
    const auto* tab = tabs_.active_tab();
    return tab && tab->group == TabGroup::Ai ? tab->session_id : 0;
}

Status WindowShell::set_tab_sessions(std::uint64_t tab_id, std::vector<std::uint64_t> session_ids) {
    TabState* tab = tabs_.find_tab_mut(tab_id);
    if (tab == nullptr) return Status::not_found("unknown tab_id for session roster");
    if (tab->group != TabGroup::Ai) return Status::refused("session roster requires an AI tab");

    const auto* previous = tab_sessions(tab_id);
    if (previous != nullptr && *previous == session_ids) return Status::ok();
    std::unordered_set<std::uint64_t> seen;
    seen.reserve(session_ids.size());
    for (const std::uint64_t sid : session_ids) {
        if (sid == 0 || !seen.insert(sid).second) {
            return Status::refused("session roster requires unique non-zero session IDs");
        }
    }
    const std::uint64_t pending = pending_session(tab_id);
    if (session_ids.empty() || (pending != 0 && !seen.count(pending))) {
        if (tab_menu_for(tab_id) == TabMenuKind::SessionMenu) close_tab_menu(tab_id);
    }
    if (!seen.count(tab->session_id)) {
        if (account_menu_ && account_menu_->tab_id == tab_id) close_tab_menu(tab_id);
        std::uint64_t replacement = session_ids.empty() ? 0 : session_ids.front();
        if (previous != nullptr && replacement != 0) {
            const auto gone = std::find(previous->begin(), previous->end(), tab->session_id);
            if (gone != previous->end()) {
                const auto next = std::find_if(std::next(gone), previous->end(), [&](std::uint64_t sid) {
                    return seen.count(sid) != 0;
                });
                if (next != previous->end()) replacement = *next;
            }
        }
        tab->session_id = replacement;
        tab->working_agents = 0;
        tab->unread_count = 0;
    }
    tab_sessions_[tab_id] = std::move(session_ids);
    sync_transcript_find();
    return Status::ok();
}

const std::vector<std::uint64_t>* WindowShell::tab_sessions(std::uint64_t tab_id) const noexcept {
    const auto it = tab_sessions_.find(tab_id);
    return it == tab_sessions_.end() ? nullptr : &it->second;
}

Status WindowShell::select_session(std::uint64_t tab_id, std::uint64_t session_id, double now_sec) {
    TabState* tab = tabs_.find_tab_mut(tab_id);
    const auto* sessions = tab_sessions(tab_id);
    if (tab == nullptr || sessions == nullptr ||
        std::find(sessions->begin(), sessions->end(), session_id) == sessions->end()) {
        return Status::not_found("session is not in this AI tab's live roster");
    }
    if (tab_menu_for(tab_id) == TabMenuKind::SessionMenu) close_tab_menu(tab_id);
    if (tab->session_id != session_id) {
        if (account_menu_ && account_menu_->tab_id == tab_id) close_tab_menu(tab_id);
        tab->session_id = session_id;
        sync_transcript_find();
        tab->working_agents = 0;
        tab->unread_count = 0;
    }
    (void)audio_.play(CueSlot::Select, lock_.draws_content(), now_sec);
    return Status::ok();
}

Status WindowShell::step_session(std::uint64_t tab_id, int direction, double now_sec, bool wrap) {
    if (direction != -1 && direction != 1) return Status::refused("session step must be -1 or 1");
    const TabState* tab = tabs_.active_tab();
    const auto* sessions = tab_sessions(tab_id);
    if (tab == nullptr || tab->tab_id != tab_id || sessions == nullptr || sessions->empty()) {
        return Status::refused("session step requires an active AI tab with a live session");
    }
    const TabMenuKind menu = tab_menu_for(tab_id);
    if ((menu != TabMenuKind::None && menu != TabMenuKind::SessionMenu) ||
        (menu == TabMenuKind::None && is_prompt_suppressed())) {
        return Status::refused("close the active window overlay before stepping sessions");
    }
    if (const Status s = open_tab_menu(tab_id, TabMenuKind::SessionMenu); !s.is_ok()) return s;
    const std::uint64_t pending = pending_session(tab_id);
    const auto current = std::find(sessions->begin(), sessions->end(), pending == 0 ? tab->session_id : pending);
    std::uint64_t next = 0;
    if (current == sessions->end()) {
        next = direction == 1 ? sessions->front() : sessions->back();
    } else if (direction == 1) {
        const auto above_end = std::next(current);
        next = above_end != sessions->end() ? *above_end : (wrap ? sessions->front() : *current);
    } else {
        next = current != sessions->begin() ? *std::prev(current) : (wrap ? sessions->back() : *current);
    }
    pending_sessions_[tab_id] = next;
    if (menu == TabMenuKind::None || next != pending) {
        (void)audio_.play(CueSlot::Step, lock_.draws_content(), now_sec);
    }
    return Status::ok();
}

std::uint64_t WindowShell::pending_session(std::uint64_t tab_id) const noexcept {
    const auto it = pending_sessions_.find(tab_id);
    return it == pending_sessions_.end() ? 0 : it->second;
}

void WindowShell::follow_session_menu(bool forward, double now_sec) {
    const auto& strip = tabs_.tabs();
    const auto current = std::find_if(strip.begin(), strip.end(), [&](const TabState& tab) {
        return tab.tab_id == tabs_.active_tab_id();
    });
    if (current == strip.end() || strip.size() < 2) return;
    const auto index = static_cast<std::size_t>(current - strip.begin());
    const auto& next = strip[(index + (forward ? 1 : strip.size() - 1)) % strip.size()];
    const auto origin = session_menu_origin_;
    if (!select_tab(next.tab_id, now_sec).is_ok()) return;
    const auto* sessions = tab_sessions(next.tab_id);
    if (next.group != TabGroup::Ai || !sessions || sessions->empty() || secrets_.is_open() ||
        active_tab_menu() != TabMenuKind::None) return;
    if (open_tab_menu(next.tab_id, TabMenuKind::SessionMenu).is_ok()) {
        session_menu_origin_ = origin;
        pending_sessions_[next.tab_id] = next.session_id;
    }
}

void WindowShell::cancel_session_selection() {
    if (active_tab_menu() != TabMenuKind::SessionMenu) return;
    const auto home = session_menu_origin_;
    close_tab_menu();
    if (!home) return;
    // A roster update may have removed either the starting tab or its session.
    // Never revive a closed session, or replace the server's chosen fallback.
    auto* tab = tabs_.find_tab_mut(home->tab_id);
    if (!tab || tab->group != TabGroup::Ai || !tabs_.select_tab(home->tab_id).is_ok()) return;
    const auto* sessions = tab_sessions(home->tab_id);
    if (tab->session_id != home->session_id && sessions &&
        std::find(sessions->begin(), sessions->end(), home->session_id) != sessions->end()) {
        tab->session_id = home->session_id;
        sync_transcript_find();
        tab->working_agents = 0;
        tab->unread_count = 0;
    }
}

void WindowShell::set_session_loader_handlers(LoaderListFn list, LoaderRestoreFn restore) {
    if (session_loader_) close_tab_menu(session_loader_->tab_id);
    loader_list_ = std::move(list);
    loader_restore_ = std::move(restore);
}

bool WindowShell::session_loader_open() const noexcept {
    return session_loader_ && session_loader_->tab_id == tabs_.active_tab_id() &&
           active_tab_menu() == TabMenuKind::Picker;
}

Status WindowShell::open_session_loader(std::uint64_t tab_id, bool clear_draft) {
    const auto* tab = tabs_.active_tab();
    if (!tab || tab->tab_id != tab_id || tab->group != TabGroup::Ai ||
        !lock_.draws_content() || is_prompt_suppressed())
        return Status::refused("Load Session requires an active AI tab");
    if (!loader_list_ || !loader_restore_)
        return Status::refused("Archived sessions are unavailable");
    const auto source = tab->session_id;
    SessionLoader loader{tab_id, {}};
    if (auto result = loader_list_(tab_id, loader.rows); !result.is_ok()) return result;
    std::sort(loader.rows.begin(), loader.rows.end(),
              [](const auto& a, const auto& b) { return a.id > b.id; });
    std::uint64_t last = 0;
    for (const auto& row : loader.rows) {
        if (!row.id || row.id == last || row.label.empty())
            return Status::refused("Invalid archived session list");
        last = row.id;
    }
    tab = tabs_.active_tab();
    if (!tab || tab->tab_id != tab_id || tab->session_id != source ||
        !lock_.draws_content() || is_prompt_suppressed())
        return Status::refused("Active conversation changed");
    if (auto result = open_tab_menu(tab_id, TabMenuKind::Picker); !result.is_ok()) return result;
    session_loader_ = std::move(loader);
    clear_composing_text();
    end_prompt_history();
    if (clear_draft && source) {
        auto& draft = draft_for_session(source);
        draft.text.clear();
        draft.caret = draft.selection_anchor = 0;
    }
    return Status::ok();
}

UiAction WindowShell::commit_session_load(std::uint64_t id, double now_sec) {
    if (!session_loader_open() || !id || !lock_.draws_content()) return {};
    const auto tab_id = session_loader_->tab_id;
    const auto source = tabs_.active_tab()->session_id;
    close_tab_menu(tab_id);
    // Another window may already have restored this session while we were choosing.
    const auto* live = tab_sessions(tab_id);
    const auto result = live && std::find(live->begin(), live->end(), id) != live->end()
        ? select_session(tab_id, id, now_sec) : loader_restore_(tab_id, id);
    if (!result.is_ok()) {
        if (source) append_session_command_notice(source, "Could not load session: " + result.message());
        return {};
    }
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "session.load", 0, id};
}

Status WindowShell::open_account_menu(std::vector<AccountChoice> choices,
                                      std::string_view selected, AccountSubmitFn submit) {
    const auto* tab = tabs_.active_tab();
    if (!tab || tab->group != TabGroup::Ai || !tab->session_id || !lock_.draws_content() ||
        is_prompt_suppressed()) return Status::refused("account menu requires an active AI session");
    if (!submit || choices.empty()) return Status::refused("account menu requires a host and choices");
    std::unordered_set<std::string_view> ids;
    std::size_t index = choices.size();
    for (std::size_t i = 0; i < choices.size(); ++i) {
        const auto& row = choices[i];
        if (row.id.empty() || row.label.empty() || !ids.insert(row.id).second)
            return Status::refused("account choices require unique IDs and labels");
        if (row.id == selected) index = i;
    }
    if (index == choices.size()) return Status::refused("current account missing from menu");
    const auto result = open_tab_menu(tab->tab_id, TabMenuKind::AccountMenu);
    if (!result.is_ok()) return result;
    account_menu_ = AccountMenuState{tab->tab_id, tab->session_id, std::move(choices),
                                     index, index, std::move(submit)};
    return Status::ok();
}

bool WindowShell::account_menu_active() const noexcept {
    const auto* tab = tabs_.active_tab();
    return account_menu_ && tab && account_menu_->tab_id == tab->tab_id &&
           account_menu_->session_id == tab->session_id && active_tab_menu() == TabMenuKind::AccountMenu;
}

UiAction WindowShell::commit_account_choice(double now_sec) {
    if (!account_menu_active()) return {};
    // Dismiss before calling the host. It can synchronously replace the roster.
    auto choice = std::move(*account_menu_);
    close_tab_menu();
    if (choice.highlighted != choice.selected &&
        !choice.submit(choice.session_id, choice.choices[choice.highlighted].id)) return {};
    (void)audio_.play(CueSlot::Select, lock_.draws_content(), now_sec);
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "account.select", 0, choice.session_id};
}

Status WindowShell::commit_session_selection(std::uint64_t tab_id, double now_sec) {
    if (tabs_.active_tab_id() != tab_id || tab_menu_for(tab_id) != TabMenuKind::SessionMenu) {
        return Status::refused("session selection requires the active session menu");
    }
    const auto pending = pending_session(tab_id);
    if (pending == 0) {
        close_tab_menu(tab_id);
        return Status::ok();
    }
    return select_session(tab_id, pending, now_sec);
}

Status WindowShell::close_tab(std::uint64_t tab_id, double now_sec) {
    Status s = tabs_.close_tab(tab_id);
    if (!s.is_ok()) return s;
    end_prompt_history();
    if (pending_archive_ && pending_archive_->tab_id == tab_id) pending_archive_.reset();
    close_tab_menu(tab_id);
    tab_sessions_.erase(tab_id);
    sync_transcript_find();
    (void)audio_.play(CueSlot::Close, lock_.draws_content(), now_sec);
    return Status::ok();
}

Status WindowShell::undo_close_tab(double now_sec, std::uint64_t* out_id) {
    Status s = tabs_.undo_close_tab(out_id);
    if (!s.is_ok()) return s;
    sync_transcript_find();
    end_prompt_history();
    (void)audio_.play(CueSlot::Open, lock_.draws_content(), now_sec);
    return Status::ok();
}

void WindowShell::sync_from_engine(sync::WindowSync& win,
                                   sync::LinkPhase link_phase,
                                   std::uint64_t heard_ms_ago,
                                   double dt_sec,
                                   const AnimationPolicy& anim) {
    renderer_.set_prompt_motion(anim.may_animate());
    for (auto it = tab_sessions_.begin(); it != tab_sessions_.end();) {
        if (tabs_.find_tab(it->first) == nullptr) {
            close_tab_menu(it->first);
            it = tab_sessions_.erase(it);
        } else {
            ++it;
        }
    }
    const ResponsiveMetrics metrics = responsive_metrics();
    session_menu_link_phase_ = link_phase;
    session_menu_heard_ms_ago_ = heard_ms_ago;
    for (const TabState& t : tabs_.tabs()) {
        if (t.group == TabGroup::Ai && t.session_id != 0) {
            KnightRiderBar& bar = cursor_for_session(t.session_id);
            bar.set_layout_policy(metrics.scanner_share_percent, metrics.person_bubble_max_percent);
            bar.set_row_width(metrics.panel_width, metrics.zoom_k);
            bar.apply_window_sync(win, t.session_id, link_phase, heard_ms_ago);
            bar.tick(dt_sec, anim);
            (void)tabs_.set_tab_activity(t.tab_id,
                                         bar.state().look == sync::CursorLook::Pulse ? bar.state().requested_agents : 0u,
                                         t.unread_count);
            if (auto cur = sync::read_replicated_session_cursor(win, t.session_id)) {
                OutOfCreditsStatus& st = session_credits_[t.session_id];
                st.out = cur->credits_out;
                if (!cur->credits_out) st.reset_at = 0;
            }
            if (auto m = sync::read_replicated_session_meter(win, t.session_id)) {
                meters_[t.session_id] = std::move(*m);
            }
            if (auto ag = sync::read_replicated_session_agents(win, t.session_id)) {
                session_agents_[t.session_id] = std::move(*ag);
            } else {
                session_agents_.erase(t.session_id);
            }
            if (auto st = sync::read_replicated_session_status(win, t.session_id)) {
                const auto existing = session_statuses_.find(t.session_id);
                if (existing == session_statuses_.end() || existing->second.record != *st) {
                    auto banner = format_session_status_banner(*st);
                    session_statuses_.insert_or_assign(t.session_id, SessionStatusSurface{std::move(*st), std::move(banner)});
                }
            } else {
                session_statuses_.erase(t.session_id);
            }
            const auto sid = std::to_string(t.session_id);
            if (auto record = win.get(sync::kKindSessionPromptQueue, sid)) {
                auto& queue = prompt_queues_[t.session_id];
                if (queue.raw != record->value && sync::decode_session_prompt_queue(record->value, queue.prompts)) {
                    queue.raw = std::move(record->value);
                }
            } else {
                prompt_queues_.erase(t.session_id);
            }
            if (auto tx_rec = win.get(sync::kKindSessionTranscript, sid)) {
                auto prev = last_synced_transcript_raw_.find(t.session_id);
                if (prev == last_synced_transcript_raw_.end() || prev->second != tx_rec->value) {
                    std::uint64_t parsed_sid = 0;
                    std::uint64_t open_turn = 0;
                    std::vector<sync::SyncedTranscriptEntry> entries;
                    if (sync::decode_synced_transcript(tx_rec->value, parsed_sid, open_turn, entries) &&
                        parsed_sid == t.session_id) {
                        SessionTranscript dst;
                        for (const auto& e : entries) {
                            switch (e.kind) {
                                case sync::SyncedTranscriptKind::Person:
                                    if (e.peer) dst.append_bus_message(e.text);
                                    else dst.append_person_message(e.text);
                                    break;
                                case sync::SyncedTranscriptKind::Ai:
                                    if (e.sealed) {
                                        const std::uint64_t tid = e.turn_id != 0 ? e.turn_id : 1u;
                                        dst.begin_ai_turn(tid);
                                        dst.append_streaming_ai(tid, e.text);
                                        dst.finish_ai_turn(tid);
                                    } else {
                                        const std::uint64_t tid = open_turn != 0 ? open_turn : (e.turn_id != 0 ? e.turn_id : 1u);
                                        dst.begin_ai_turn(tid);
                                        dst.append_streaming_ai(tid, e.text);
                                    }
                                    break;
                                case sync::SyncedTranscriptKind::CommandNotice:
                                    if (e.tool) dst.append_tool_line(e.text, e.peer);
                                    else dst.append_command_notice(e.text, false, {}, nullptr, e.account_email_end);
                                    break;
                            }
                        }
                        if (open_turn != 0 && !dst.has_open_turn()) {
                            dst.begin_ai_turn(open_turn);
                        }
                        transcripts_[t.session_id].adopt_synced_content(std::move(dst));
                        last_synced_transcript_raw_[t.session_id] = tx_rec->value;
                    }
                }
            } else if (auto prev = last_synced_transcript_raw_.find(t.session_id);
                       prev != last_synced_transcript_raw_.end()) {
                last_synced_transcript_raw_.erase(prev);
                if (auto it = transcripts_.find(t.session_id); it != transcripts_.end()) {
                    it->second.clear();
                }
            }
        }
    }
    images_.sync_with_window(win, ++frame_counter_);
}

std::uint64_t WindowShell::request_unlock(double now_sec) {
    const std::uint64_t att = lock_.prompt();
    if (att == 0 || !auth_) return 0;
    auth_->request(att, [this, now_sec](std::uint64_t resp_att, LockAnswer ans, std::string detail) {
        lock_.answer(resp_att, ans, now_sec, std::move(detail));
    });
    return att;
}

void WindowShell::relock(LockReason why) {
    if (session_loader_) close_tab_menu(session_loader_->tab_id);
    help_.reset();
    cancel_prompt_selection();
    pending_archive_.reset();
    cancel_transcript_drag();
    if (auth_) auth_->cancel();
    lock_.relock(why);
}

void WindowShell::tick_lock(double now_sec) {
    lock_.tick(now_sec);
    if (!lock_.draws_content() && session_loader_) close_tab_menu(session_loader_->tab_id);
    if (!lock_.draws_content()) {
        help_.reset();
        pending_archive_.reset();
    }
}

bool WindowShell::record_user_input(double now_sec) { return lock_.input(now_sec); }

Status WindowShell::game_attempt_lock_override(const std::string& action) {
    return lock_.reject_game_lock_action("game_starlark", action);
}

void WindowShell::set_panel_tree(std::uint32_t, WidgetTree tree) {
    rendered_tab_id_ = 0;
    painted_transcript_session_ = 0;
    live_tree_ = std::move(tree);
    const auto& nodes = live_tree_.nodes();
    const auto composer = std::find_if(nodes.begin(), nodes.end(), [](const WidgetNode& node) {
        return node.kind == WidgetKind::Composer && node.visible && node.enabled && node.focusable;
    });
    const auto prompt = composer == nodes.end() ? kInvalidNode : composer->id;
    const auto previous_prompt = renderer_.prompt_widget_id();
    if (prompt != previous_prompt) {
        renderer_.set_prompt_widget_id(prompt);
        if (prompt != kInvalidNode || renderer_.focused_widget_id() == previous_prompt) {
            renderer_.set_focused_widget_id(kInvalidNode);
        }
    }
    if (secrets_.is_open()) {
        refresh_secret_overlay();
    }
}

void WindowShell::set_panel_starlark_error(std::uint32_t panel_id,
                                           std::string panel_name,
                                           std::string summary,
                                           std::string detail) {
    for (DiagnosticBannerState& d : diagnostics_) {
        if (d.panel_widget_id == panel_id) {
            d.active = true;
            d.panel_name = std::move(panel_name);
            d.summary = std::move(summary);
            d.error_detail = std::move(detail);
            d.last_good_kept = true;
            return;
        }
    }
    diagnostics_.push_back(DiagnosticBannerState{
        true, panel_id, std::move(panel_name), std::move(summary), std::move(detail), true});
}

void WindowShell::clear_panel_starlark_error(std::uint32_t panel_id) {
    for (DiagnosticBannerState& d : diagnostics_) {
        if (d.panel_widget_id == panel_id) d.active = false;
    }
}

ResponsiveMetrics WindowShell::responsive_metrics() const noexcept {
    return compute_responsive_metrics(chrome_, form_factor_, viewport_w_, viewport_h_, safe_, phone_in_tab_,
                                      voice_phase_ != VoiceBarPhase::Hidden);
}

namespace {

constexpr float kSessionLabelCell = 8.0f;
constexpr float kSessionMenuLabelInsets = 60.0f;
constexpr float kSessionMenuRowHeight = 44.0f;
constexpr float kSessionMenuGap = 4.0f;
constexpr float kSessionMenuMaxWidth = 352.0f;

bool starts_utf8_scalar(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0u) != 0x80u;
}

std::size_t session_label_columns(std::string_view label) {
    return static_cast<std::size_t>(std::count_if(label.begin(), label.end(), starts_utf8_scalar));
}

void fit_session_label(std::string& label, float width) {
    const auto columns = static_cast<std::size_t>(std::max(0.0f, width) / kSessionLabelCell);
    if (session_label_columns(label) <= columns) return;
    if (columns == 0) {
        label.clear();
        return;
    }
    std::size_t remaining = columns - 1;
    auto end = label.begin();
    for (; end != label.end(); ++end) {
        if (!starts_utf8_scalar(*end)) continue;
        if (remaining == 0) break;
        --remaining;
    }
    label.resize(static_cast<std::size_t>(end - label.begin()));
    label += "…";
}

}  // namespace

void WindowShell::layout_session_menu(const ResponsiveMetrics& metrics, const sync::WindowSync* replica,
                                      std::string_view unnamed) {
    const auto tab_id = tabs_.active_tab_id();
    const auto* ids = tab_sessions(tab_id);
    const auto* tab = tabs_.active_tab();
    if (session_loader_open()) {
        auto& loader = *session_loader_;
        const float available = metrics.viewport_w - safe_.left - safe_.right;
        const float height = metrics.viewport_h - safe_.top - safe_.bottom;
        if (available <= 0 || height < 2 * kSessionMenuRowHeight) return;
        const float width = std::min(available, kSessionMenuMaxWidth);
        const auto capacity = static_cast<std::size_t>(height / kSessionMenuRowHeight) - 1;
        const auto count = std::min(capacity, std::max<std::size_t>(1, loader.rows.size()));
        const auto lower = loader.highlighted >= count ? loader.highlighted + 1 - count : 0;
        const auto upper = loader.rows.size() > count ? std::min(loader.highlighted, loader.rows.size() - count) : 0;
        loader.first_visible = std::clamp(loader.first_visible, lower, upper);
        const float h = static_cast<float>(count + 1) * kSessionMenuRowHeight;
        const float x = safe_.left + (available - width) * 0.5f;
        const float y = safe_.top + (height - h) * 0.5f;
        rendered_menu_tab_ = tab_id;
        session_menu_overlay_.bounds = {x, y, width, h};
        auto& rows = session_menu_overlay_.rows;
        rows.resize(count + 1);
        for (std::size_t i = 0; i <= count; ++i) {
            auto& row = rows[i];
            row.rect = {x, y + static_cast<float>(i) * kSessionMenuRowHeight, width, kSessionMenuRowHeight};
            row.selected = row.highlighted = false;
            row.cursor = sync::CursorLook::None;
            row.session_id = 0;
            if (i == 0) row.label = "Load Session";
            else if (loader.rows.empty()) row.label = "No archived sessions";
            else {
                const auto index = loader.first_visible + i - 1;
                row.session_id = loader.rows[index].id;
                row.label = loader.rows[index].label;
                row.highlighted = index == loader.highlighted;
            }
            fit_session_label(row.label, width - kSessionMenuLabelInsets);
        }
        return;
    }
    const auto& tab_rects = rendered_tab_strip_.tabs;
    const auto anchor = std::find_if(tab_rects.begin(), tab_rects.end(),
                                     [tab_id](const TabRect& rect) { return rect.tab_id == tab_id; });
    const bool accounts = account_menu_active();
    if ((!accounts && (!ids || ids->empty())) || !tab || anchor == tab_rects.end()) return;

    const auto visible_anchor = rendered_tab_strip_.clipped_tab(*anchor);
    if (visible_anchor.w <= 0.0f) return;
    const float x = visible_anchor.x;
    const float y = anchor->y + anchor->h + kSessionMenuGap;
    const float available = metrics.viewport_w - safe_.right - x - kSessionMenuGap;
    const float below_anchor = metrics.viewport_h - safe_.bottom - y;
    if (available <= 0.0f || below_anchor <= 0.0f) return;

    rendered_menu_tab_ = tab_id;
    auto& rows = session_menu_overlay_.rows;
    const auto visible_rows = static_cast<std::size_t>(std::ceil(below_anchor / kSessionMenuRowHeight));
    const auto total = accounts ? account_menu_->choices.size() : ids->size();
    rows.resize(std::min(total, visible_rows));
    float widest = anchor->w;
    const auto pending = pending_session(tab_id);
    const auto lit = accounts ? account_menu_->highlighted :
        static_cast<std::size_t>(std::find(ids->begin(), ids->end(), pending ? pending : tab->session_id) - ids->begin());
    const auto start = lit < total && lit >= rows.size() ? lit + 1 - rows.size() : 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto& row = rows[i];
        if (accounts) {
            // One-based, local row tokens are valid for this menu only.
            row.session_id = start + i + 1;
            row.label = account_menu_->choices[start + i].label;
            widest = std::max(widest, static_cast<float>(session_label_columns(row.label)) *
                                     kSessionLabelCell + kSessionMenuLabelInsets);
            row.selected = start + i == account_menu_->selected;
            row.highlighted = start + i == account_menu_->highlighted;
            row.cursor = sync::CursorLook::None;
            continue;
        }
        row.session_id = (*ids)[start + i];
        row.label = replica ? session_menu_label(*replica, row.session_id, unnamed) : std::string(unnamed);
        widest = std::max(widest, static_cast<float>(session_label_columns(row.label)) * kSessionLabelCell + kSessionMenuLabelInsets);
        row.selected = row.session_id == tab->session_id;
        row.highlighted = row.session_id == pending;
        row.cursor = sync::CursorLook::Grey;
        if (replica) {
            row.cursor = sync::cursor_look(sync::replicated_cursor_of(
                *replica, row.session_id, session_menu_link_phase_, session_menu_heard_ms_ago_));
            // Link loss belongs to the window. The session menu keeps a solid grey dot.
            if (row.cursor == sync::CursorLook::Outline || row.cursor == sync::CursorLook::None) {
                row.cursor = sync::CursorLook::Grey;
            }
        }
    }

    const float width = std::min(available, std::min(widest, std::max(anchor->w, kSessionMenuMaxWidth)));
    float top = y;
    for (auto& row : rows) {
        row.rect = {x, top, width, std::min(kSessionMenuRowHeight, y + below_anchor - top)};
        fit_session_label(row.label, width - kSessionMenuLabelInsets);
        top += row.rect.h;
    }
    session_menu_overlay_.bounds = {x, y, width, top - y};
}

const SessionMenuRow* WindowShell::session_menu_row_at(float px, float py) const noexcept {
    if (rendered_menu_tab_ != tabs_.active_tab_id() ||
        (active_tab_menu() != TabMenuKind::SessionMenu && !account_menu_active() && !session_loader_open()) ||
        !session_menu_overlay_.bounds.contains(px, py)) return nullptr;
    const auto index = static_cast<std::size_t>((py - session_menu_overlay_.bounds.y) / kSessionMenuRowHeight);
    return index < session_menu_overlay_.rows.size() ? &session_menu_overlay_.rows[index] : nullptr;
}

UiAction WindowShell::click_native_tab(float px, float py, double now_sec) {
    if (!native_tab_strip_drawn_ || is_prompt_suppressed() ||
        px < rendered_tab_strip_.lane_x ||
        px >= rendered_tab_strip_.lane_x + rendered_tab_strip_.lane_width) return {};
    const auto& rects = rendered_tab_strip_.tabs;
    const auto tab = std::find_if(rects.begin(), rects.end(), [px, py](const TabRect& rect) {
        return Rect{rect.x, rect.y, rect.w, rect.h}.contains(px, py);
    });
    if (tab == rects.end()) return {};
    const auto active = tabs_.active_tab_id();
    if (tab->tab_id != active) {
        if (!select_tab(tab->tab_id, now_sec).is_ok()) return {};
        return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "tab.select", 0};
    }
    const auto* ids = tab_sessions(active);
    if (form_factor_ == FormFactor::Desktop && ids && ids->size() >= 2 &&
        open_tab_menu(active, TabMenuKind::SessionMenu).is_ok()) {
        return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "session.open", 0};
    }
    return {};
}

void WindowShell::move_session_menu_pointer(float px, float py) {
    if (!lock_.draws_content()) return;
    if (const auto* row = session_menu_row_at(px, py)) {
        if (session_loader_open()) {
            const auto& rows = session_loader_->rows;
            const auto it = std::find_if(rows.begin(), rows.end(),
                                         [row](const auto& entry) { return entry.id == row->session_id; });
            if (it != rows.end()) session_loader_->highlighted = static_cast<std::size_t>(it - rows.begin());
            return;
        }
        if (account_menu_active()) {
            account_menu_->highlighted = row->session_id - 1;
            return;
        }
        const auto active = tabs_.active_tab_id();
        const auto* ids = tab_sessions(active);
        if (ids && std::find(ids->begin(), ids->end(), row->session_id) != ids->end()) {
            pending_sessions_[active] = row->session_id;
        }
    }
}

void WindowShell::release_session_menu_pointer(float px, float py, double now_sec) {
    const auto pressed = std::exchange(pressed_menu_session_, 0);
    if (pressed == 0 || !lock_.input(now_sec)) return;
    if (const auto* row = session_menu_row_at(px, py); row && row->session_id == pressed) {
        if (session_loader_open()) {
            (void)commit_session_load(pressed, now_sec);
        } else if (account_menu_active()) {
            account_menu_->highlighted = pressed - 1;
            (void)commit_account_choice(now_sec);
        } else {
            (void)select_session(tabs_.active_tab_id(), pressed, now_sec);
        }
    }
}

RenderedFrame WindowShell::render_active_frame(std::uint64_t anim_step, const sync::WindowSync* session_replica,
                                                std::string_view unnamed_session, bool show_native_tabs) {
    if (session_loader_ && !session_loader_open()) close_tab_menu(session_loader_->tab_id);
    sync_transcript_find();
    if (composing_session_ != 0 && focused_composer_session() != composing_session_) clear_composing_text();
    const ResponsiveMetrics m = responsive_metrics();
    const bool secret_on_active = secrets_.is_open() &&
                                  (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id());
    WidgetTree& active_tree = secret_on_active ? overlay_tree_ : live_tree_;
    rendered_tab_id_ = tabs_.active_tab_id();
    sync_active_draft_to_tree(active_tree);
    const TabState* tab = tabs_.active_tab();
    SessionTranscript* transcript = nullptr;
    if (tab && tab->group == TabGroup::Ai) {
        const auto it = transcripts_.find(tab->session_id);
        if (it != transcripts_.end()) {
            transcript = &it->second;
            transcript->set_reply_image_column_fraction(form_factor_ == FormFactor::Desktop ? 2.0f / 3.0f : 1.0f);
        }
    }
    for (WidgetNode& node : active_tree.nodes_mut()) {
        if (node.session_transcript) {
            node.transcript = transcript;
            node.session_id = transcript == nullptr ? 0 : tab->session_id;
            node.transcript_find = !secret_on_active && active_tab_menu() == TabMenuKind::None &&
                                           transcript_find_ ? &*transcript_find_ : nullptr;
            node.transcript_hide_mode = &hide_mode_;
            const auto cursor = cursors_.find(node.session_id);
            node.cursor_look = cursor == cursors_.end() ? sync::CursorLook::None : cursor->second.state().look;
            node.cursor_agents = cursor == cursors_.end() ? 0u : cursor->second.state().requested_agents;
            node.cursor_child_count = cursor == cursors_.end() ? 0u : cursor->second.state().child_count;
            node.transcript_cursor_height = node.cursor_look == sync::CursorLook::None ? 0.0f : 28.0f * m.zoom_k;
            const auto draft = drafts_.find(node.session_id);
            node.held_preview.clear();
            if (draft != drafts_.end() && !draft->second.held_text.empty()) {
                node.held_preview = draft->second.held_text;
                for (char& ch : node.held_preview) {
                    if (ch == '\t') ch = ' ';
                }
            }
        }
    }
    if (secret_on_active) {
        help_.reset();
        renderer_.set_active_modal_id(secret_modal_id_);
        pending_archive_.reset();
        if (active_tab_menu() == TabMenuKind::SessionMenu || account_menu_active() || session_loader_open()) close_tab_menu();
    }
    renderer_.set_active_menu_open(active_tab_menu() != TabMenuKind::None || secret_on_active);
    rendered_menu_tab_ = 0;
    const bool show_session_menu = lock_.draws_content() &&
        (active_tab_menu() == TabMenuKind::SessionMenu || account_menu_active() || session_loader_open());
    native_tab_strip_drawn_ = lock_.draws_content() && show_native_tabs && m.show_tab_strip;
    if (native_tab_strip_drawn_ || show_session_menu) {
        if (account_menu_active()) {
            auto menu_chrome = chrome_;
            menu_chrome.account_caption = account_menu_->choices[account_menu_->selected].label;
            rendered_tab_strip_ = tabs_.compute_layout(menu_chrome, m.viewport_w, safe_, form_factor_);
        } else {
            rendered_tab_strip_ = tabs_.compute_layout(chrome_, m.viewport_w, safe_, form_factor_);
        }
    }
    if (show_session_menu) {
        layout_session_menu(m, session_replica, unnamed_session);
    }
    const auto question = archive_question_open() ? std::optional<QuestionOverlay>(archive_question(m)) : std::nullopt;
    const auto* banner = status_banner_for_tab(tabs_.active_tab_id());
    const NativeTabStrip strip{rendered_tab_strip_, tabs_, chrome_.tab_style};
    const auto frame = renderer_.render_frame(active_tree, diagnostics_.data(), diagnostics_.size(), lock_, m, anim_step,
                                  question ? &*question : nullptr,
                                  rendered_menu_tab_ ? &session_menu_overlay_ : nullptr,
                                  native_tab_strip_drawn_ ? &strip : nullptr,
                                  banner ? std::string_view(banner->summary) : std::string_view{},
                                  banner && banner->severity == SessionStatusSeverity::Error,
                                  help_ ? &*help_ : nullptr);
    painted_transcript_session_ = !secret_on_active && !frame.content_blanked && transcript != nullptr
                                      ? tab->session_id
                                      : 0;
    return frame;
}

bool WindowShell::scroll_transcript_at(float x, float y, float delta_y, double now_sec) {
    if (archive_question_open() || active_tab_menu() != TabMenuKind::None ||
        !std::isfinite(delta_y) || delta_y == 0.0f || !lock_.draws_content() ||
        is_prompt_suppressed()) {
        return false;
    }
    const auto& strip = rendered_tab_strip_;
    if (native_tab_strip_drawn_ && strip.scroll_range > 0.0f &&
        Rect{strip.lane_x, strip.strip_y, strip.lane_width, strip.strip_height}.contains(x, y)) {
        tabs_.scroll_by(-delta_y);
        return true;
    }
    if (painted_transcript_session_ == 0) return false;
    const TabState* tab = tabs_.find_tab(tabs_.active_tab_id());
    if (!tab || tab->group != TabGroup::Ai || tab->session_id != painted_transcript_session_) return false;
    const auto hit = renderer_.transcript_viewport_at(live_tree_, x, y);
    if (!hit) return false;

    auto& transcript = transcripts_.at(tab->session_id);
    const auto viewport = transcript.viewport(hide_mode_, hit->w, hit->h);
    const double wanted = static_cast<double>(viewport.scroll_y) - delta_y;
    const float next_scroll_y = static_cast<float>(std::clamp(wanted, 0.0, static_cast<double>(viewport.max_scroll_y)));
    transcript.scroll_to(next_scroll_y, viewport.max_scroll_y);
    (void)lock_.input(now_sec);
    return true;
}

SessionTranscript* WindowShell::active_viewport_transcript() noexcept {
    if (archive_question_open() || active_tab_menu() != TabMenuKind::None ||
        !lock_.draws_content() || painted_transcript_session_ == 0 ||
        is_prompt_suppressed()) return nullptr;
    const auto* tab = tabs_.find_tab(tabs_.active_tab_id());
    if (!tab || tab->group != TabGroup::Ai || tab->session_id != painted_transcript_session_) return nullptr;
    const auto found = transcripts_.find(tab->session_id);
    return found == transcripts_.end() ? nullptr : &found->second;
}

void WindowShell::cancel_transcript_drag() noexcept {
    if (!transcript_drag_) return;
    const auto found = transcripts_.find(transcript_drag_->session_id);
    if (found != transcripts_.end()) found->second.clear_viewport_selection();
    transcript_drag_.reset();
}

bool WindowShell::update_transcript_drag(float px, float py, bool released, double now_sec) {
    if (!transcript_drag_) return false;
    auto* transcript = active_viewport_transcript();
    if (!transcript || transcript_drag_->session_id != painted_transcript_session_ ||
        !std::isfinite(px) || !std::isfinite(py) || !lock_.input(now_sec)) {
        cancel_transcript_drag();
        return false;
    }

    const auto rect = transcript_drag_->content;
    auto viewport = transcript->viewport(hide_mode_, rect.w, rect.h);
    if (viewport.line_count == 0) {
        cancel_transcript_drag();
        return false;
    }

    const float local_y = py - rect.y;
    const float inside_y = std::clamp(local_y, 0.0f, std::nextafter(rect.h, 0.0f));
    if (!released && local_y != inside_y) {
        const float overshoot = std::clamp(local_y - inside_y, -rect.h, rect.h);
        transcript->set_scroll_y(viewport.scroll_y + overshoot);
        viewport = transcript->viewport(hide_mode_, rect.w, rect.h);
        transcript->set_scroll_y(viewport.scroll_y);
    }
    transcript->extend_viewport_selection(transcript->viewport_line_at(static_cast<double>(viewport.scroll_y) + inside_y), px - rect.x);
    if (released) transcript_drag_.reset();
    return true;
}

bool WindowShell::transfer_transcript_selection(double now_sec, bool (*write_text)(std::string_view)) {
    auto* transcript = active_viewport_transcript();
    if (!transcript || !write_text || !transcript->has_viewport_selection()) return false;
    const auto focused = renderer_.focused_widget_id();
    if (focused >= live_tree_.nodes().size() || live_tree_.nodes()[focused].transcript != transcript ||
        !lock_.input(now_sec)) return false;
    const auto bundle = transcript->copy_viewport_selection();
    return bundle.has_content && write_text(bundle.plain_text);
}

UiAction WindowShell::click(float px, float py, double now_sec, bool extend_selection,
                            bool wait_for_session_release) {
    cancel_session_menu_pointer();
    cancel_prompt_selection();
    clear_composing_text();
    if (!lock_.draws_content() || !lock_.input(now_sec)) {
        pending_archive_.reset();
        (void)request_unlock(now_sec);
        return UiAction{UiActionKind::PromptUnlock, kInvalidNode, "prompt_unlock", 0};
    }
    cancel_transcript_drag();
    if (help_) return {};
    if (archive_question_open()) {
        if (archive_question(responsive_metrics()).card.contains(px, py)) return {};
        pending_archive_.reset();
        (void)audio_.play(CueSlot::Close, lock_.draws_content(), now_sec);
        return UiAction{UiActionKind::DismissModal, kInvalidNode, "archive_session_cancelled", 0};
    }
    if (active_tab_menu() == TabMenuKind::SessionMenu || account_menu_active() || session_loader_open()) {
        if (const auto* row = session_menu_row_at(px, py)) {
            const auto sid = row->session_id;
            if (wait_for_session_release) {
                move_session_menu_pointer(px, py);
                pressed_menu_session_ = sid;
                return {};
            }
            if (session_loader_open()) return commit_session_load(sid, now_sec);
            if (account_menu_active()) {
                account_menu_->highlighted = sid - 1;
                return commit_account_choice(now_sec);
            }
            if (select_session(tabs_.active_tab_id(), sid, now_sec).is_ok()) {
                return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "session.select", 0};
            }
            return {};
        }
        close_tab_menu();
        return UiAction{UiActionKind::DismissModal, kInvalidNode, "session.dismiss", 0};
    }
    if (const auto tab_action = click_native_tab(px, py, now_sec); tab_action.kind != UiActionKind::None) {
        return tab_action;
    }
    UiAction act = renderer_.handle_pointer_click(px, py, lock_);
    if (act.kind == UiActionKind::JumpToTranscriptLatest) {
        const TabState* tab = tabs_.find_tab(tabs_.active_tab_id());
        if (tab == nullptr || tab->group != TabGroup::Ai || tab->session_id != act.session_id ||
            secrets_.is_open() || active_tab_menu() != TabMenuKind::None) {
            return UiAction{};
        }
        const auto transcript = transcripts_.find(act.session_id);
        if (transcript != transcripts_.end()) transcript->second.jump_to_latest();
        return act;
    }
    if (transcript_find_open()) {
        auto& bar = *transcript_find_;
        if (act.action_id == "transcript_find_previous") bar.search.previous();
        else if (act.action_id == "transcript_find_next") bar.search.next();
        else if (act.action_id == "transcript_find_field") bar.focused = true;
        else bar.focused = false;
    }
    if (auto* transcript = active_viewport_transcript(); transcript && act.kind == UiActionKind::None) {
        std::uint32_t widget = kInvalidNode;
        if (const auto area = renderer_.transcript_viewport_at(live_tree_, px, py, &widget)) {
            const auto viewport = transcript->viewport(hide_mode_, area->w, area->h);
            if (viewport.line_count != 0 &&
                transcript->begin_viewport_selection(transcript->viewport_line_at(static_cast<double>(viewport.scroll_y) + py - area->y),
                                                     px - area->x)) {
                transcript_drag_ = TranscriptDrag{painted_transcript_session_, *area};
                renderer_.set_focused_widget_id(widget);
                return UiAction{};
            }
        }
        transcript->clear_viewport_selection();
    }
    if (act.kind == UiActionKind::SendDiagnosticToAi && act.diag_index < diagnostics_.size()) {
        const DiagnosticBannerState& d = diagnostics_[act.diag_index];
        ai_diagnostics_.push_back("Panel '" + d.panel_name + "' Starlark error: " + d.summary + "\n" + d.error_detail);
        (void)audio_.play(CueSlot::Send, lock_.draws_content(), now_sec);
    }
    if (act.kind == UiActionKind::ActivateWidget && !is_prompt_suppressed() &&
        rendered_tab_id_ == tabs_.active_tab_id() && act.widget_id < live_tree_.nodes().size()) {
        const WidgetNode& node = live_tree_.nodes()[act.widget_id];
        const TabState* active = tabs_.find_tab(rendered_tab_id_);
        const std::uint64_t session = node.session_id ? node.session_id : (active ? active->session_id : 0);
        if (session != 0) {
            if (const auto offset = renderer_.composer_offset_at(node, px, py)) {
                auto [entry, inserted] = drafts_.try_emplace(session);
                DraftState& draft = entry->second;
                if (inserted) {
                    draft.text = node.text;
                    draft.selection_anchor = node.selection_anchor;
                }
                draft.caret = draft_edit::boundary(draft.text, *offset);
                if (!extend_selection) draft.selection_anchor = draft.caret;
                prompt_drag_widget_ = act.widget_id;
                prompt_drag_session_ = session;
                prompt_drag_tab_ = rendered_tab_id_;
            }
        }
    }
    return act;
}

std::uint64_t WindowShell::focused_composer_session() const noexcept {
    if (!lock_.draws_content() || is_prompt_suppressed() ||
        (transcript_find_open() && transcript_find_->focused)) return 0;
    const TabState* active = tabs_.find_tab(tabs_.active_tab_id());
    if (active == nullptr || active->group != TabGroup::Ai || active->session_id == 0 ||
        active->tab_id != rendered_tab_id_) return 0;
    const auto id = renderer_.focused_widget_id();
    if (id >= live_tree_.nodes().size()) return 0;
    const WidgetNode& node = live_tree_.nodes()[id];
    if (node.kind != WidgetKind::Composer || !node.visible || !node.enabled) return 0;
    if (node.session_id != 0 && node.session_id != active->session_id) return 0;
    return active->session_id;
}

bool WindowShell::insert_committed_text(std::string_view text, double now_sec) {
    clear_composing_text();
    if (text.empty() || !lock_.input(now_sec)) return false;
    if (insert_transcript_find_text(text)) return true;
    const auto sid = focused_composer_session();
    if (sid == 0) return false;
    end_prompt_history();
    auto& draft = draft_for_session(sid);
    draft_edit::replace_selection(draft.text, draft.caret, draft.selection_anchor, text);
    return true;
}

void WindowShell::update_composing_text(std::string_view text, std::size_t offset, std::size_t caret) {
    const auto sid = focused_composer_session();
    if (offset == 0) clear_composing_text();
    if (sid == 0 || (offset != 0 && (sid != composing_session_ || offset != composing_text_.size()))) return;
    (void)draft_for_session(sid);
    composing_session_ = sid;
    composing_text_.append(text);
    composing_caret_ = std::min(caret, composing_text_.size());
}

void WindowShell::clear_composing_text() noexcept {
    composing_session_ = 0;
    composing_text_.clear();
    composing_caret_ = 0;
}

void WindowShell::end_prompt_history() noexcept {
    prompt_recall_.reset();
}

std::size_t WindowShell::prompt_history_position(std::uint64_t session_id) const {
    std::size_t count = 0;
    if (const auto* transcript = find_transcript_for_session(session_id)) {
        for (const auto& entry : transcript->committed_entries()) {
            if (entry.kind == TranscriptEntryKind::Person && !entry.text.empty()) ++count;
        }
    }
    const auto queue = prompt_queues_.find(session_id);
    if (queue != prompt_queues_.end()) count += queue->second.prompts.size();
    return count;
}

void WindowShell::remember_slash_submission(std::uint64_t session_id, std::size_t position, std::string text) {
    slash_submissions_[session_id].push_back({position, std::move(text)});
}

std::vector<std::string> WindowShell::prompt_history(std::uint64_t session_id) const {
    std::vector<std::string_view> prompts;
    if (const auto* transcript = find_transcript_for_session(session_id)) {
        for (const auto& entry : transcript->committed_entries()) {
            if (entry.kind == TranscriptEntryKind::Person && !entry.text.empty()) prompts.push_back(entry.text);
        }
    }
    const auto queue = prompt_queues_.find(session_id);
    if (queue != prompt_queues_.end()) {
        for (const auto& text : queue->second.prompts) prompts.push_back(text);
    }
    std::multimap<std::size_t, std::string_view> commands;
    const auto slash = slash_submissions_.find(session_id);
    if (slash != slash_submissions_.end()) {
        for (const auto& command : slash->second) {
            commands.emplace(std::min(command.position, prompts.size()), command.text);
        }
    }
    std::vector<std::string> newest_first;
    const auto add = [&](std::string_view text) {
        if (newest_first.empty() || newest_first.back() != text) newest_first.emplace_back(text);
    };
    auto command = commands.rbegin();
    for (std::size_t i = prompts.size();; --i) {
        while (command != commands.rend() && command->first == i) add((command++)->second);
        if (i == 0) break;
        add(prompts[i - 1]);
    }
    return newest_first;
}

bool WindowShell::route_prompt_history(const KeyEvent& ev) {
    if (ev.key == KeyCode::Escape || ev.key == KeyCode::Enter) {
        end_prompt_history();
        return false;
    }
    // A history key belongs only to the active conversation's focused composer.
    const TabState* tab = tabs_.find_tab(tabs_.active_tab_id());
    const auto focus = renderer_.focused_widget_id();
    if (!lock_.draws_content() || is_prompt_suppressed() ||
        (transcript_find_open() && transcript_find_->focused) ||
        tab == nullptr || tab->group != TabGroup::Ai || tab->session_id == 0 ||
        focus >= live_tree_.nodes().size()) return false;
    const WidgetNode& node = live_tree_.nodes()[focus];
    if (node.kind != WidgetKind::Composer || !node.visible || !node.enabled ||
        (node.session_id != 0 && node.session_id != tab->session_id)) return false;

    const bool older = ev.key == KeyCode::Up;
    if ((!older && ev.key != KeyCode::Down) || ev.ctrl || ev.alt || ev.shift || ev.super_or_cmd) return false;
    const auto draft_it = drafts_.find(tab->session_id);
    const DraftState* draft = draft_it == drafts_.end() ? nullptr : &draft_it->second;
    const bool has_quotes = draft != nullptr &&
        (!draft->quoted_images.empty() || !draft->quoted_text_blocks.empty());
    if (prompt_recall_) {
        const auto& recall = *prompt_recall_;
        const auto& text = recall.newest_first[recall.index];
        if (recall.tab_id != tab->tab_id || recall.session_id != tab->session_id ||
            draft == nullptr || has_quotes || draft->text != text ||
            (text.find('\n') != std::string::npos &&
             (draft->caret != text.size() || draft->has_selection()))) end_prompt_history();
    }
    if (!prompt_recall_) {
        if (!older || has_quotes || (draft != nullptr && !draft->text.empty())) return false;
        PromptRecall recall{tab->tab_id, tab->session_id, prompt_history(tab->session_id), 0};
        if (recall.newest_first.empty()) return false;
        prompt_recall_ = std::move(recall);
    } else if (older) {
        if (prompt_recall_->index + 1 == prompt_recall_->newest_first.size()) return true;
        ++prompt_recall_->index;
    } else if (prompt_recall_->index == 0) {
        end_prompt_history();
    } else {
        --prompt_recall_->index;
    }

    auto& current = draft_for_session(tab->session_id);
    if (prompt_recall_) current.text = prompt_recall_->newest_first[prompt_recall_->index];
    else current.text.clear();
    current.selection_anchor = current.caret = current.text.size();
    return true;
}

void WindowShell::move_prompt_selection(float px, float py, double now_sec) {
    if (prompt_drag_widget_ == kInvalidNode) return;
    if (!lock_.draws_content() || is_prompt_suppressed() || prompt_drag_tab_ != tabs_.active_tab_id() ||
        prompt_drag_tab_ != rendered_tab_id_ || prompt_drag_widget_ != renderer_.focused_widget_id() ||
        prompt_drag_widget_ >= live_tree_.nodes().size()) {
        cancel_prompt_selection();
        return;
    }
    const WidgetNode& node = live_tree_.nodes()[prompt_drag_widget_];
    const TabState* active = tabs_.find_tab(prompt_drag_tab_);
    const std::uint64_t session = node.session_id ? node.session_id : (active ? active->session_id : 0);
    const auto draft = drafts_.find(prompt_drag_session_);
    if (session != prompt_drag_session_ || draft == drafts_.end()) {
        cancel_prompt_selection();
        return;
    }
    if (const auto offset = renderer_.composer_offset_at(node, px, py)) {
        draft->second.caret = *offset;
        (void)lock_.input(now_sec);
    } else {
        cancel_prompt_selection();
    }
}

static void update_transcript_find(TranscriptFindBar& bar, std::string_view query) {
    if (query != bar.search.query()) bar.revealed.reset();
    bar.search.set_query(query);
    bar.caret = std::min(bar.caret, bar.search.query().size());
    bar.selection_anchor = std::min(bar.selection_anchor, bar.search.query().size());
}

static void edit_transcript_find(TranscriptFindBar& bar, const KeyEvent& ev, bool command) {
    const auto& text = bar.search.query();
    if (ev.key == KeyCode::CharA) {
        bar.selection_anchor = 0;
        bar.caret = text.size();
    } else if (ev.key == KeyCode::Backspace || ev.key == KeyCode::ForwardDelete) {
        auto next = text;
        draft_edit::erase(next, bar.caret, bar.selection_anchor, ev.key == KeyCode::ForwardDelete);
        update_transcript_find(bar, next);
    } else {
        const bool forward = ev.key == KeyCode::Right || ev.key == KeyCode::End;
        draft_edit::move(text, bar.caret, bar.selection_anchor, forward, ev.shift,
                         command || ev.key == KeyCode::Home || ev.key == KeyCode::End);
    }
}

void WindowShell::sync_transcript_find() {
    const auto* tab = tabs_.active_tab();
    const auto tab_id = tab ? tab->tab_id : 0;
    const auto sid = tab && tab->group == TabGroup::Ai ? tab->session_id : 0;
    if (transcript_find_tab_ == tab_id && transcript_find_session_ == sid) return;

    // Save only the field. Matches belong to the visible units at the next paint.
    if (transcript_find_session_ && (transcript_find_ || !find_query_.empty())) {
        SavedFind saved;
        saved.query = find_query_;
        if (transcript_find_) {
            saved.open = true;
            saved.focused = transcript_find_->focused;
            saved.selection_anchor = transcript_find_->selection_anchor;
            saved.caret = transcript_find_->caret;
        }
        session_find_[transcript_find_session_] = std::move(saved);
    }
    if (tab_id != transcript_find_tab_) {
        for (auto& entry : session_find_) entry.second.open = false;
    }
    transcript_find_.reset();
    transcript_find_tab_ = tab_id;
    transcript_find_session_ = sid;
    find_query_.clear();
    const auto it = session_find_.find(sid);
    if (it == session_find_.end()) return;
    auto& saved = it->second;
    find_query_ = std::move(saved.query);
    if (saved.open) {
        auto& bar = transcript_find_.emplace();
        bar.search.set_query(find_query_);
        bar.focused = saved.focused;
        bar.selection_anchor = saved.selection_anchor;
        bar.caret = saved.caret;
    }
    session_find_.erase(it);
}

const TranscriptFindBar* WindowShell::active_transcript_find() const noexcept {
    return transcript_find_open() ? &*transcript_find_ : nullptr;
}

bool WindowShell::transcript_find_open() const noexcept {
    const TabState* tab = tabs_.active_tab();
    return transcript_find_ && tab && transcript_find_tab_ == tab->tab_id &&
           transcript_find_session_ == tab->session_id && lock_.draws_content();
}

bool WindowShell::insert_transcript_find_text(std::string_view text) {
    sync_transcript_find();
    if (!lock_.draws_content() || secrets_.is_open() || active_tab_menu() != TabMenuKind::None ||
        !transcript_find_open() || !transcript_find_->focused) return false;
    auto& bar = *transcript_find_;
    auto next = bar.search.query();
    const auto newline = text.find_first_of("\r\n");
    // Insert only enough bytes to reach the limit and check its UTF-8 boundary.
    const auto fragment = text.substr(0, std::min(newline, ::nexus::window::TranscriptSearch::query_limit + 4));
    draft_edit::replace_selection(next, bar.caret, bar.selection_anchor, fragment);
    update_transcript_find(bar, next);
    find_query_ = bar.search.query();
    return true;
}

bool WindowShell::transfer_prompt_selection(bool cut, double now_sec,
                                            bool (*write_text)(std::string_view)) {
    const auto sid = focused_composer_session();
    if (sid == 0 || !lock_.input(now_sec)) return false;
    const auto found = drafts_.find(sid);
    if (found == drafts_.end()) return false;
    auto& draft = found->second;
    const std::string_view text = draft.text;
    const auto range = std::minmax({draft_edit::boundary(text, draft.caret),
                                    draft_edit::boundary(text, draft.selection_anchor)});
    if (range.first == range.second || !write_text(text.substr(range.first, range.second - range.first))) return false;
    if (cut) {
        draft_edit::replace_selection(draft.text, draft.caret, draft.selection_anchor, {});
        end_prompt_history();
    }
    return true;
}

UiAction WindowShell::key_press(const KeyEvent& ev, double now_sec) {
    sync_transcript_find();
    if (ev.key == KeyCode::Escape) end_prompt_history();
    if (!lock_.draws_content() || !lock_.input(now_sec)) {
        pending_archive_.reset();
        end_prompt_history();
        if (ev.key == KeyCode::Enter || ev.key == KeyCode::Space) {
            (void)request_unlock(now_sec);
        }
        return UiAction{UiActionKind::BlockedWhileLocked, kInvalidNode, {}, 0};
    }
    if (help_) {
        if (ev.key == KeyCode::Escape && !ev.repeated) {
            help_.reset();
            restore_composer_focus();
            return UiAction{UiActionKind::DismissModal, kInvalidNode, "help.dismiss", 0};
        }
        if (ev.key == KeyCode::Home || (ev.super_or_cmd && ev.key == KeyCode::Up)) help_->scroll = 0;
        else if (ev.key == KeyCode::End || (ev.super_or_cmd && ev.key == KeyCode::Down)) help_->scroll = help_->limit;
        else if (ev.key == KeyCode::Up) scroll_help(-help_->line);
        else if (ev.key == KeyCode::Down) scroll_help(help_->line);
        else if (ev.key == KeyCode::Space) scroll_help(ev.shift ? -help_->page : help_->page);
        return {};
    }
    const bool secret_on_active = secrets_.is_open() &&
                                  (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id());
    if (secret_on_active) {
        if (ev.key == KeyCode::Enter) {
            const SecretPromptOutcome res = submit_secret_dialog();
            return UiAction{res == SecretPromptOutcome::Stored ? UiActionKind::ActivateWidget : UiActionKind::None,
                            renderer_.focused_widget_id(),
                            res == SecretPromptOutcome::Stored ? std::string_view("ask_pill_stored")
                                                               : std::string_view("ask_pill_retry"),
                            0};
        }
        if (ev.key == KeyCode::Escape) {
            (void)cancel_secret_dialog(false);
            return UiAction{UiActionKind::DismissModal, kInvalidNode, "ask_card_cancelled", 0};
        }
        if (ev.key == KeyCode::Backspace) {
            secrets_.backspace();
            refresh_secret_overlay();
            return UiAction{UiActionKind::None, secret_pill_id_, "ask_pill_backspace", 0};
        }
    }
    if (secret_on_active) pending_archive_.reset();
    if (archive_question_open()) {
        if (ev.repeated) return {};
        if (ev.key == KeyCode::Escape) {
            pending_archive_.reset();
            (void)audio_.play(CueSlot::Close, lock_.draws_content(), now_sec);
            return UiAction{UiActionKind::DismissModal, kInvalidNode, "archive_session_cancelled", 0};
        }
        if (ev.key != KeyCode::Enter || ev.super_or_cmd || ev.ctrl || ev.alt || ev.shift) return {};
        const std::uint64_t tab_id = pending_archive_->tab_id;
        const std::uint64_t session_id = pending_archive_->session_id;
        pending_archive_.reset();
        const auto target = archive_target_(tab_id, session_id);
        if (!target || target->session_id != session_id) return {};
        return submit_session_archive(tab_id, session_id, CueSlot::Select, now_sec);
    }
    const auto active_menu = active_tab_menu();
    if (active_menu != TabMenuKind::None && ev.key == KeyCode::Escape) {
        if (ev.repeated) return {};
        if (active_menu == TabMenuKind::SessionMenu) cancel_session_selection();
        else close_tab_menu();
        return UiAction{UiActionKind::DismissModal, kInvalidNode, "tab_menu_dismissed", 0};
    }
    if (session_loader_open() && !secret_on_active) {
        auto& loader = *session_loader_;
        const auto count = loader.rows.size();
        if (!count || ev.repeated || ev.shift || ev.super_or_cmd || ev.ctrl || ev.alt) return {};
        if (ev.key == KeyCode::Up || ev.key == KeyCode::Down) {
            loader.highlighted = (loader.highlighted + (ev.key == KeyCode::Down ? 1 : count - 1)) % count;
        } else if (ev.key == KeyCode::Enter) {
            return commit_session_load(loader.rows[loader.highlighted].id, now_sec);
        }
        return {};
    }
    if (account_menu_active() && !secret_on_active) {
        auto& menu = *account_menu_;
        if (ev.key == KeyCode::Up || ev.key == KeyCode::Down) {
            const auto count = menu.choices.size();
            menu.highlighted = (menu.highlighted + (ev.key == KeyCode::Down ? 1 : count - 1)) % count;
        } else if (ev.key == KeyCode::Enter && !ev.repeated) {
            return commit_account_choice(now_sec);
        }
        return {};
    }
    if (active_menu == TabMenuKind::SessionMenu && !secret_on_active) {
        const bool command = !ev.shift && !ev.ctrl &&
                             (ev.mac_mode ? ev.super_or_cmd && !ev.alt : ev.alt && !ev.super_or_cmd);
        const bool plain = !ev.shift && !ev.ctrl && !ev.super_or_cmd && !ev.alt;
        if (ev.key == KeyCode::Left || ev.key == KeyCode::Right) {
            if (command && !ev.repeated) follow_session_menu(ev.key == KeyCode::Right, now_sec);
            return {};
        }
        if ((command || plain) && (ev.key == KeyCode::Up || ev.key == KeyCode::Down)) {
            (void)step_session(tabs_.active_tab_id(), ev.key == KeyCode::Down ? 1 : -1, now_sec);
            return {};
        }
        if ((command || plain) && ev.key == KeyCode::Enter) {
            if (!ev.repeated && pending_session(tabs_.active_tab_id()) != 0)
                (void)commit_session_selection(tabs_.active_tab_id(), now_sec);
            return {};
        }
        if (!command || (ev.key != KeyCode::CharN && ev.key != KeyCode::CharW)) return {};
    }
    if (route_prompt_history(ev)) return {};
    const auto sid = focused_composer_session();
    if (sid != 0) {
#if defined(__APPLE__)
        const bool by_word = !ev.super_or_cmd && (ev.alt || ev.ctrl);
#else
        const bool by_word = !ev.alt && (ev.mac_mode ? (ev.ctrl || ev.super_or_cmd)
                                                     : (ev.ctrl && !ev.super_or_cmd));
#endif
        const bool remove = ev.key == KeyCode::Backspace || ev.key == KeyCode::ForwardDelete;
        const bool horizontal = ev.key == KeyCode::Left || ev.key == KeyCode::Right;
        if (by_word && (remove || horizontal)) {
            if (remove) end_prompt_history();
            auto& draft = draft_for_session(sid);
            draft_edit::edit_word(draft.text, draft.caret, draft.selection_anchor,
                                  ev.key == KeyCode::Right || ev.key == KeyCode::ForwardDelete,
                                  ev.shift, remove);
            return {};
        }
    }
    if (sid != 0 && !ev.alt) {
        const bool command = ev.mac_mode ? ev.super_or_cmd : ev.ctrl;
        const bool plain = !ev.super_or_cmd && !ev.ctrl;
        if (ev.key == KeyCode::Enter && ev.shift && plain) {
            (void)insert_committed_text("\n", now_sec);
            return {};
        }
        if (plain && (ev.key == KeyCode::Backspace || ev.key == KeyCode::ForwardDelete)) {
            auto& draft = draft_for_session(sid);
            end_prompt_history();
            draft_edit::erase(draft.text, draft.caret, draft.selection_anchor,
                              ev.key == KeyCode::ForwardDelete);
            return {};
        }
        if ((plain || command) &&
            (ev.key == KeyCode::Left || ev.key == KeyCode::Right ||
             ev.key == KeyCode::Home || ev.key == KeyCode::End)) {
            auto& draft = draft_for_session(sid);
            draft_edit::move(draft.text, draft.caret, draft.selection_anchor,
                             ev.key == KeyCode::Right || ev.key == KeyCode::End,
                             ev.shift, command || ev.key == KeyCode::Home || ev.key == KeyCode::End);
            return {};
        }
        if (command && ev.key == KeyCode::CharA) {
            auto& draft = draft_for_session(sid);
            draft.selection_anchor = 0;
            draft.caret = draft.text.size();
            return {};
        }
        // A committed text event carries the space. The key must not activate the composer.
        if (ev.key == KeyCode::Space) return {};
    }
    const ResponsiveMetrics m = responsive_metrics();
    WidgetTree& active_tree = secret_on_active ? overlay_tree_ : live_tree_;
    renderer_.set_active_menu_open(active_tab_menu() != TabMenuKind::None || secret_on_active);
    if (!secret_on_active && active_tab_menu() == TabMenuKind::None && transcript_find_ &&
        transcript_find_open()) {
        auto& bar = *transcript_find_;
        const bool command = ev.mac_mode ? ev.super_or_cmd : ev.ctrl || ev.alt;
        if (!command && ev.key == KeyCode::Escape) {
            transcript_find_.reset();
            renderer_.set_focused_widget_id(renderer_.prompt_widget_id());
            return UiAction{UiActionKind::FocusChanged, renderer_.focused_widget_id(), {}, 0};
        }
        if ((command && ev.key == KeyCode::CharG) || (!command && bar.focused && ev.key == KeyCode::Enter)) {
            if (ev.shift) bar.search.previous();
            else bar.search.next();
            return UiAction{};
        }
        if (bar.focused && ((command && ev.key == KeyCode::CharA) ||
                            ev.key == KeyCode::Backspace || ev.key == KeyCode::ForwardDelete ||
                            ev.key == KeyCode::Left || ev.key == KeyCode::Right ||
                            ev.key == KeyCode::Home || ev.key == KeyCode::End)) {
            edit_transcript_find(bar, ev, command);
            find_query_ = bar.search.query();
            return UiAction{};
        }
        if (bar.focused && ev.key == KeyCode::Space) return UiAction{};
        if (ev.key == KeyCode::Tab) bar.focused = false;
    }
    UiAction act = renderer_.route_key(ev, active_tree, lock_, m);
    if (act.kind == UiActionKind::ShortcutNewSession) {
        const TabState* tab = tabs_.active_tab();
        const TabMenuKind menu = active_tab_menu();
        if (secret_on_active || tab == nullptr || tab->group != TabGroup::Ai ||
            (menu != TabMenuKind::None && menu != TabMenuKind::SessionMenu)) {
            return {};
        }
        if (menu == TabMenuKind::SessionMenu) close_tab_menu();
    }
    if (act.kind == UiActionKind::DismissModal) {
        for (WidgetNode& n : active_tree.nodes_mut()) {
            if ((n.kind == WidgetKind::Modal && n.modal_open) || n.menu_popup_open) {
                n.modal_open = false;
                n.menu_popup_open = false;
            }
        }
    }
    if (act.kind == UiActionKind::ShortcutFind) {
        const TabState* tab = tabs_.find_tab(tabs_.active_tab_id());
        if (!secret_on_active && active_tab_menu() == TabMenuKind::None && tab && tab->group == TabGroup::Ai) {
            (void)transcript_for_session(tab->session_id);
            if (!transcript_find_open()) {
                transcript_find_.emplace();
                transcript_find_->search.set_query(find_query_);
            }
            transcript_find_tab_ = tab->tab_id;
            transcript_find_session_ = tab->session_id;
            transcript_find_->focused = true;
            transcript_find_->selection_anchor = 0;
            transcript_find_->caret = transcript_find_->search.query().size();
        }
    } else if (act.kind == UiActionKind::ShortcutUndoCloseTab) {
        (void)undo_close_tab(now_sec);
    } else if (act.kind == UiActionKind::ShortcutCloseTab && tabs_.active_tab_id() != 0) {
        if (ev.repeated || secret_on_active) return {};
        const TabState* tab = tabs_.active_tab();
        if (tab != nullptr && tab->group == TabGroup::Ai) {
            return request_session_archive(*tab, now_sec);
        }
        (void)close_tab(tabs_.active_tab_id(), now_sec);
    } else if (act.kind == UiActionKind::ShortcutToggleHideMode) {
        toggle_hide_mode();
    }
    return act;
}

store::Bytes WindowShell::save_handover() const {
    WindowHandoverState st;
    st.lock_enabled = lock_.enabled();
    st.locked = !lock_.draws_content();
    st.active_tab_id = tabs_.active_tab_id();
    st.tabs = tabs_.tabs();
    st.closed_tabs = tabs_.undo_tabs();
    st.session_drafts = drafts_;
    st.session_selections = selections_;
    st.find_query = find_query_;
    st.phone_in_tab = phone_in_tab_;
    st.voice_phase = voice_phase_;
    st.hide_mode = hide_mode_.enabled;
    st.terminals.reserve(terminals_.size());
    for (const auto& kv : terminals_) {
        st.terminals.push_back(kv.second.export_handover(kv.first));
    }
    for (const auto& kv : transcripts_) {
        st.session_transcripts[kv.first] = kv.second.export_handover();
    }
    st.session_credits = session_credits_;
    return encode_window_handover(st);
}

Status WindowShell::restore_handover(store::ByteSpan data) {
    cancel_prompt_selection();
    rendered_tab_id_ = 0;
    WindowHandoverState st;
    Status s = decode_window_handover(data, st);
    if (!s.is_ok()) return s;
    restore_handover_state(std::move(st));
    return Status::ok();
}

void WindowShell::restore_handover_state(WindowHandoverState st) {
    pending_archive_.reset();
    painted_transcript_session_ = 0;
    tabs_.replace_all(std::move(st.tabs), st.active_tab_id, std::move(st.closed_tabs));
    end_prompt_history();
    tab_sessions_.clear();
    pending_sessions_.clear();
    session_menu_origin_.reset();
    if (session_loader_) {
        tab_menus_.erase(session_loader_->tab_id);
        session_loader_.reset();
    }
    if (account_menu_) {
        tab_menus_.erase(account_menu_->tab_id);
        account_menu_.reset();
    }
    for (auto it = tab_menus_.begin(); it != tab_menus_.end();) {
        if (it->second == TabMenuKind::SessionMenu) it = tab_menus_.erase(it);
        else ++it;
    }
    selections_ = std::move(st.session_selections);
    session_find_.clear();
    transcript_find_.reset();
    transcript_find_tab_ = 0;
    transcript_find_session_ = 0;
    find_query_.clear();
    sync_transcript_find();
    find_query_ = std::move(st.find_query);
    phone_in_tab_ = st.phone_in_tab;
    voice_phase_ = st.voice_phase;
    hide_mode_.enabled = st.hide_mode;
    terminals_.clear();
    for (const TerminalHandoverState& term_st : st.terminals) {
        TerminalTabView tv(term_st.held_id, term_st.cols, term_st.rows);
        tv.restore_handover(term_st);
        terminals_.emplace(term_st.tab_id, std::move(tv));
    }
    cancel_transcript_drag();
    transcripts_.clear();
    for (const auto& kv : st.session_transcripts) {
        SessionTranscript tx;
        tx.restore_handover(kv.second);
        transcripts_.emplace(kv.first, std::move(tx));
    }
    restore_composer_drafts(std::move(st.session_drafts));
    session_credits_ = std::move(st.session_credits);
    if (st.lock_enabled && st.locked) {
        lock_.relock(LockReason::Launch);
    }
}

KnightRiderBar& WindowShell::cursor_for_session(std::uint64_t session_id) { return cursors_[session_id]; }

TerminalTabView& WindowShell::terminal_for_tab(std::uint64_t tab_id, std::uint64_t held_id) {
    auto it = terminals_.find(tab_id);
    if (it == terminals_.end()) {
        auto [ins, ok] = terminals_.emplace(tab_id, TerminalTabView(held_id));
        (void)ok;
        return ins->second;
    }
    return it->second;
}

DraftState& WindowShell::draft_for_session(std::uint64_t session_id) {
    ++composer_revision_;
    return drafts_[session_id];
}

void WindowShell::restore_composer_drafts(std::map<std::uint64_t, DraftState> drafts) {
    drafts_ = std::move(drafts);
    for (const auto& [sid, draft] : drafts_) {
        if (!draft.held_text.empty()) (void)transcript_for_session(sid);
    }
    ++composer_revision_;
}

TranscriptSelection& WindowShell::selection_for_session(std::uint64_t session_id) { return selections_[session_id]; }

const TerminalTabView* WindowShell::find_terminal_for_tab(std::uint64_t tab_id) const noexcept {
    const auto it = terminals_.find(tab_id);
    return it == terminals_.end() ? nullptr : &it->second;
}

std::string WindowShell::session_menu_label(const sync::WindowSync& win, std::uint64_t session_id,
                                            std::string_view unnamed) const {
    auto name = sync::read_replicated_session_name(win, session_id);
    return name.empty() ? std::string(unnamed) : name;
}

void WindowShell::show_session_name_answer(std::uint64_t session_id, const sync::CommandResult& result,
                                          std::string_view unnamed) {
    if (!result.accepted) return;
    const auto name = sync::decode_session_name_answer(result.payload);
    if (!name) return;
    std::string answer = "**Name**\n";
    const auto label = name->empty() ? unnamed : std::string_view(*name);
    for (const char ch : label) {
        if (std::string_view("\\`*_[]<>").find(ch) != std::string_view::npos) answer.push_back('\\');
        answer.push_back(ch);
    }
    append_session_command_notice(session_id, std::move(answer));
}

SessionTranscript& WindowShell::transcript_for_session(std::uint64_t session_id) { return transcripts_[session_id]; }

const SessionTranscript* WindowShell::find_transcript_for_session(std::uint64_t session_id) const noexcept {
    const auto it = transcripts_.find(session_id);
    return it == transcripts_.end() ? nullptr : &it->second;
}

const sync::SessionMeter* WindowShell::meter_for_session(std::uint64_t session_id) const noexcept {
    auto it = meters_.find(session_id);
    return it == meters_.end() ? nullptr : &it->second;
}

SessionStatusBanner format_session_status_banner(const sync::SessionStatusRecord& status) {
    SessionStatusBanner out;
    std::uint64_t parsed_sid = 0;
    if (sync::parse_canonical_session_id(status.session_id, parsed_sid)) {
        out.session_id = parsed_sid;
    }
    if (!status.uncertain_dispatch && !status.has_terminal_error && !status.driver_down &&
        !status.sign_in_held && !status.credits_out) {
        return out;
    }

    out.active = true;
    auto append_detail = [&](const std::string& part) {
        if (part.empty()) return;
        if (!out.detail.empty()) out.detail += " | ";
        out.detail += part;
    };

    if (status.uncertain_dispatch) {
        out.severity = status.driver_down ? SessionStatusSeverity::Error : SessionStatusSeverity::Warning;
        out.code = status.error_code.empty() ? "dispatch_uncertain" : status.error_code;
        out.summary = "Prompt delivery unconfirmed — check transcript before retrying";
        append_detail(status.error_message);
        if (!status.uncertain_request_id.empty()) {
            append_detail("request=" + status.uncertain_request_id);
        }
        if (status.last_exit_status.has_value()) {
            append_detail("exit=" + std::to_string(*status.last_exit_status));
        }
        return out;
    }

    if (status.sign_in_held) {
        out.severity = SessionStatusSeverity::Warning;
        out.code = status.error_code.empty() ? "sign_in_held" : status.error_code;
        out.summary = "Sign-in required";
        append_detail(status.error_message.empty() ? "Driver is held waiting for account sign-in." : status.error_message);
        return out;
    }

    if (status.credits_out) {
        out.severity = SessionStatusSeverity::Warning;
        out.code = status.error_code.empty() ? "credits_out" : status.error_code;
        out.summary = "Account out of credits";
        append_detail(status.error_message.empty() ? "Waiting for account credits reset." : status.error_message);
        return out;
    }

    out.severity = SessionStatusSeverity::Error;
    out.code = status.error_code.empty() ? (status.driver_down ? "driver_down" : "turn_error") : status.error_code;
    out.summary = status.driver_down ? "Driver stopped" : "Turn failed";
    if (status.last_exit_status.has_value()) {
        out.summary += " (exit " + std::to_string(*status.last_exit_status) + ")";
    }
    append_detail(status.error_message.empty()
                      ? (status.driver_down ? "Driver process is not running." : "The last turn ended with an error.")
                      : status.error_message);
    return out;
}

const sync::SessionStatusRecord* WindowShell::session_status_for(std::uint64_t session_id) const noexcept {
    auto it = session_statuses_.find(session_id);
    return it == session_statuses_.end() ? nullptr : &it->second.record;
}

const SessionStatusBanner* WindowShell::status_banner_for_session(std::uint64_t session_id) const noexcept {
    const auto it = session_statuses_.find(session_id);
    return it != session_statuses_.end() && it->second.banner.active ? &it->second.banner : nullptr;
}

const SessionStatusBanner* WindowShell::status_banner_for_tab(std::uint64_t tab_id) const noexcept {
    const TabState* tab = tabs_.find_tab(tab_id);
    return tab && tab->group == TabGroup::Ai && tab->session_id != 0 ? status_banner_for_session(tab->session_id) : nullptr;
}

std::optional<SessionStatusBanner> WindowShell::session_status_banner_for(std::uint64_t session_id) const {
    const auto* banner = status_banner_for_session(session_id);
    return banner ? std::optional<SessionStatusBanner>(*banner) : std::nullopt;
}

std::optional<SessionStatusBanner> WindowShell::active_session_status_banner() const {
    const auto* banner = status_banner_for_tab(tabs_.active_tab_id());
    return banner ? std::optional<SessionStatusBanner>(*banner) : std::nullopt;
}

bool WindowShell::tab_has_error(std::uint64_t tab_id) const noexcept {
    return status_banner_for_tab(tab_id) != nullptr;
}

const sync::SessionAgentsRecord* WindowShell::agents_for_session(std::uint64_t session_id) const noexcept {
    auto it = session_agents_.find(session_id);
    return it == session_agents_.end() ? nullptr : &it->second;
}

std::string WindowShell::format_agents_for_session(std::uint64_t session_id,
                                                   const std::map<std::string, std::string>& default_efforts,
                                                   const std::vector<std::string>& catalog_order) const {
    const sync::SessionAgentsRecord* rec = agents_for_session(session_id);
    if (rec == nullptr) {
        sync::SessionAgentsRecord empty;
        empty.session_id = session_id;
        return format_agents_table(empty, default_efforts, catalog_order);
    }
    return format_agents_table(*rec, default_efforts, catalog_order);
}

std::string WindowShell::format_usage_for_session(std::uint64_t session_id) const {
    const sync::SessionMeter* m = meter_for_session(session_id);
    if (m != nullptr) {
        return format_antigravity_usage(*m);
    }
    sync::SessionMeter empty;
    empty.session_id = session_id;
    empty.harness = "antigravity";
    return format_antigravity_usage(empty);
}

void WindowShell::append_session_command_notice(std::uint64_t session_id,
                                                std::string notice_text,
                                                std::string_view harness) {
    transcript_for_session(session_id).append_command_notice(
        std::move(notice_text), true, harness, meter_for_session(session_id));
}

void WindowShell::invalidate_transcript_layouts() noexcept {
    for (auto& kv : layout_caches_) {
        kv.second.clear();
    }
}

void WindowShell::set_hide_mode_config(HideModeConfig cfg) {
    hide_mode_ = std::move(cfg);
    invalidate_transcript_layouts();
}

void WindowShell::set_session_credits_out(std::uint64_t session_id, OutOfCreditsStatus status) {
    session_credits_[session_id] = std::move(status);
}

std::optional<OutOfCreditsStatus> WindowShell::raw_credits_for_session(std::uint64_t session_id) const {
    const auto it = session_credits_.find(session_id);
    if (it == session_credits_.end() || !it->second.out) return std::nullopt;
    return it->second;
}

std::optional<OutOfCreditsStatus> WindowShell::out_of_credits_for_session(std::uint64_t session_id) const {
    const auto it = session_credits_.find(session_id);
    if (it == session_credits_.end() || !it->second.out) return std::nullopt;
    const auto cit = cursors_.find(session_id);
    const sync::CursorState shown = (cit != cursors_.end()) ? cit->second.state().cursor_state : sync::CursorState::None;
    if (!sync::shows_out_of_credits(shown, true)) return std::nullopt;
    return it->second;
}

void WindowShell::clear_account_credits(std::string_view account) {
    if (account.empty()) return;
    for (auto& kv : session_credits_) {
        if (kv.second.account == account && kv.second.out) {
            kv.second.out = false;
            kv.second.reset_at = 0;
            auto cit = cursors_.find(kv.first);
            if (cit != cursors_.end() && cit->second.state().cursor_state == sync::CursorState::OutOfCredits) {
                cit->second.apply_sync_cursor(sync::CursorState::Idle, 0, true);
            }
        }
    }
}

}  // namespace nexus::app::window
