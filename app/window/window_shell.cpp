#include "window_shell.h"
#include "composer.h"
#include "draft_edit.h"
#include "prompt_outbox.h"
#include "quoted_image_codec.h"

#include <cmath>
#include <cstring>

#include <algorithm>
#include <iterator>
#include <unordered_set>
#include <utility>

namespace nexus::app::window {

namespace {
inline constexpr std::uint32_t kHandoverMagic = 0x3148574Eu;  // "NWH1"
inline constexpr std::uint16_t kHandoverVersion = 8u;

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

// The closed tabs a handover takes: past that the next window refuses all of it.
constexpr std::size_t kHandoverClosedTabs = 1024;

store::Bytes encode_window_handover(const WindowHandoverState& st) {
    store::Writer w;
    // Version 8 has the text scale and the tabs' places, 7 the held text, 6 the quoted: each with all before it, and only
    // where there is some.
    const bool has_chosen = st.text_steps.has_value() || !st.tab_places.empty();
    const bool has_text_quotes = std::any_of(st.session_drafts.begin(), st.session_drafts.end(),
        [](const auto& draft) { return !draft.second.quoted_text_blocks.empty(); });
    const bool has_held = has_chosen || std::any_of(st.session_drafts.begin(), st.session_drafts.end(),
        [](const auto& draft) { return !draft.second.held_text.empty() || !draft.second.returned.empty(); });
    w.u32(kHandoverMagic);
    // The oldest version that holds it all, so that an older window takes it over.
    w.u16(has_chosen ? kHandoverVersion : has_held ? 7u : has_text_quotes ? 6u : 5u);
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
        if (has_held) {
            w.str(kv.second.held_text);
            write_returned(w, kv.second);
        }
        w.u64(kv.second.caret);
        w.u64(kv.second.selection_anchor);
        w.u32(static_cast<std::uint32_t>(kv.second.quoted_images.size()));
        for (const QuotedImageRef& img : kv.second.quoted_images) write_quoted_image(w, img);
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

    if (has_chosen) {
        w.u8(st.text_steps ? 1u : 0u);
        w.u32(static_cast<std::uint32_t>(st.text_steps.value_or(0)));
        w.u32(static_cast<std::uint32_t>(st.tab_places.size()));
        for (const TabPlace& place : st.tab_places) {
            w.str(place.key);
            w.str(place.group);
        }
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
    if (!r.ok() || closed_cnt > kHandoverClosedTabs) return Status::refused("window handover invalid closed count");
    st.closed_tabs.reserve(closed_cnt);
    for (std::uint32_t i = 0; i < closed_cnt; ++i) {
        TabState t;
        if (!read_tab(t)) return Status::refused("window handover corrupt closed entry");
        st.closed_tabs.push_back(std::move(t));
    }

    // Each is 32 bytes at the least. No fewer are taken for being many: they are the person's words.
    const std::uint32_t draft_cnt = r.u32();
    if (!r.ok() || draft_cnt > r.remaining() / 32u) return Status::refused("window handover invalid draft count");
    for (std::uint32_t i = 0; i < draft_cnt; ++i) {
        const std::uint64_t sid = r.u64();
        DraftState d;
        d.text = r.str();
        if (version >= 7u) {
            d.held_text = r.str();
            if (!read_returned(r, d)) return Status::refused("window handover invalid held text");
        }
        d.caret = static_cast<std::size_t>(r.u64());
        d.selection_anchor = static_cast<std::size_t>(r.u64());
        const std::uint32_t qcnt = r.u32();
        if (!r.ok() || qcnt > kHandoverImages) return Status::refused("window handover invalid quote count");
        for (std::uint32_t q = 0; q < qcnt; ++q) {
            QuotedImageRef img;
            (void)read_quoted_image(r, img);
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
        if (version >= 8u) {
            const bool chosen = r.u8() != 0;
            const auto steps = static_cast<std::int32_t>(r.u32());
            if (chosen) st.text_steps = steps;
            const std::uint32_t places = r.u32();
            if (!r.ok() || places > 4096) return Status::refused("window handover invalid place count");
            for (std::uint32_t i = 0; i < places && r.ok(); ++i) {
                std::string key = r.str();
                st.tab_places.push_back({std::move(key), r.str()});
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
    return Status::ok();
}

void WindowShell::on_ai_turn_finished(std::uint64_t session_id) {
    if (session_id == 0) return;
    auto it = cursors_.find(session_id);
    if (it != cursors_.end()) {
        it->second.apply_sync_cursor(sync::CursorState::Idle, 0, true);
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

void WindowShell::set_painter_cards(bool drawn) {
    if (drawn == painter_cards_) return;
    painter_cards_ = drawn;
    if (secrets_.is_open()) refresh_secret_overlay();   // the hand-drawn dialog goes, or stands in again
}

Status WindowShell::open_picker(std::string kind, std::string rows) {
    const auto* tab = tabs_.active_tab();
    if (kind.empty() || !painter_cards_ || !lock_.draws_content() || disconnected_holds() || tab == nullptr || tab->group != TabGroup::Ai ||
        tab->session_id == 0) {
        return Status::refused("no picker opens here");
    }
    cancel_prompt_selection();
    picker_ = WindowPicker{std::move(kind), {}, std::move(rows), tab->tab_id, tab->session_id};
    renderer_.set_active_menu_open(true);
    return Status::ok();
}

bool WindowShell::point_picker(std::string value) {
    if (picker() == nullptr) return false;
    picker_.value = std::move(value);
    return true;
}

void WindowShell::close_picker() noexcept {
    if (picker_.kind.empty()) return;
    picker_ = {};
    // The prompt has the keyboard again from this input on, not from the next frame.
    renderer_.set_active_menu_open(active_tab_menu() != TabMenuKind::None);
    if (!secrets_.is_open()) restore_composer_focus();
}

void WindowShell::settle_picker() noexcept {
    if (!picker_.kind.empty() && (!picker_is_here() || secret_dialog_covers() || disconnected_holds())) close_picker();
}

bool WindowShell::picker_is_here() const noexcept {
    const auto* tab = tabs_.active_tab();
    return tab != nullptr && picker_.tab_id == tab->tab_id && picker_.session_id == tab->session_id;
}

const WindowPicker* WindowShell::picker() const noexcept {
    const bool shows = !picker_.kind.empty() && picker_is_here() && painter_cards_ &&
                       lock_.draws_content();
    return shows ? &picker_ : nullptr;
}

bool WindowShell::disconnected_holds() const noexcept {
    const auto* tab = tabs_.active_tab();
    if (!painter_cards_ || !lock_.draws_content()) return false;
    const bool covers = tab != nullptr && disconnect_covers(tab->group);
    return (disconnect_.shown() && covers) || (!link_refusal_.empty() && (covers || tab == nullptr));
}

void WindowShell::end_held_tab_input() {
    if (active_tab_menu() != TabMenuKind::None) close_tab_menu();
    close_picker();   // what it lists is the server's
    cancel_prompt_selection();
    cancel_transcript_drag();
    clear_composing_text();
    const auto* tab = tabs_.active_tab();
    const auto shown = tab != nullptr ? transcripts_.find(tab->session_id) : transcripts_.end();
    if (shown != transcripts_.end()) shown->second.clear_viewport_selection();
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
        active_tab_menu() == TabMenuKind::SessionMenu) {
        close_tab_menu();
    }
    if (painter_cards_) {
        secret_modal_id_ = kInvalidNode;
        secret_pill_id_ = kInvalidNode;
        overlay_tree_.clear();
        renderer_.set_active_modal_id(kInvalidNode);
        return;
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
                                         std::string request_id,
                                         std::string line,
                                         std::size_t most_bytes) {
    const TabState* tab = tabs_.find_tab(tab_id);
    if (tab_id != 0 && tab == nullptr) return Status::not_found("unknown tab_id for AI vault prompt");
    if (tab_id != 0 && tab->group != TabGroup::Ai) return Status::refused("AI vault prompt requires an AI tab");
    if (!secrets_.is_open()) {
        pre_secret_focus_id_ = renderer_.focused_widget_id();
    }
    Status s = secrets_.open_ai_vault_prompt(
        tab_id, std::move(ai_name), std::move(account), std::move(key_name), std::move(request_id),
        std::move(line), most_bytes);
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
        tab_menus_.erase(tab_id);
        pending_sessions_.erase(tab_id);
        if (tab_id == tabs_.active_tab_id()) restore_composer_focus();
        return Status::ok();
    }
    if (disconnected_holds() && tab_id == tabs_.active_tab_id()) return Status::refused("the server is lost");
    if (kind != TabMenuKind::SessionMenu) pending_sessions_.erase(tab_id);
    tab_menus_[tab_id] = kind;
    if (tab_id == tabs_.active_tab_id()) {
        renderer_.set_active_menu_open(true);
    }
    return Status::ok();
}

void WindowShell::close_tab_menu(std::uint64_t tab_id) noexcept {
    const std::uint64_t target = (tab_id == 0) ? tabs_.active_tab_id() : tab_id;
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

std::string WindowShell::archive_question_label() const {
    return archive_question_open() ? pending_archive_->label : std::string();
}

QuestionOverlay WindowShell::archive_question(const ResponsiveMetrics& metrics) const noexcept {
    const float w = std::clamp(metrics.viewport_w - 24.0f, 1.0f, 440.0f);
    const float h = std::clamp(metrics.viewport_h - 24.0f, 1.0f, 56.0f);
    return QuestionOverlay{pending_archive_->title,
                           Rect{(metrics.viewport_w - w) * 0.5f, (metrics.viewport_h - h) * 0.5f, w, h}};
}

void WindowShell::set_logout_submit_handler(LogoutSubmitFn submit) {
    pending_logout_.reset();
    logout_submit_ = std::move(submit);
}

bool WindowShell::logout_question_open() const noexcept {
    return lock_.draws_content() && pending_logout_ && pending_logout_->tab_id == tabs_.active_tab_id();
}

std::string WindowShell::logout_question_account() const {
    return logout_question_open() ? pending_logout_->account : std::string();
}

QuestionOverlay WindowShell::logout_question(const ResponsiveMetrics& metrics) const noexcept {
    const float w = std::clamp(metrics.viewport_w - 24.0f, 1.0f, 440.0f);
    const float h = std::clamp(metrics.viewport_h - 24.0f, 1.0f, 56.0f);
    // The hand-drawn fallback names the account; the game's card shows its email (window_cards.star logout).
    // The title lives in the pending question: the overlay only keeps a view of it (as the archive's does).
    return QuestionOverlay{pending_logout_->title,
                           Rect{(metrics.viewport_w - w) * 0.5f, (metrics.viewport_h - h) * 0.5f, w, h}};
}

UiAction WindowShell::request_logout_question(std::uint64_t tab_id, std::uint64_t session_id,
                                              const std::string& account) {
    if (!logout_submit_ || account.empty()) return {};
    pending_archive_.reset();   // one question at a time
    close_tab_menu(tab_id);
    pending_logout_ = PendingLogout{tab_id, session_id, "Log out of " + account + "?", account};
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "ask_logout_question", 0};
}

UiAction WindowShell::submit_logout_question(std::uint64_t tab_id, std::uint64_t session_id) {
    if (!logout_submit_ || !logout_submit_(tab_id, session_id)) return {};
    (void)sounds_.raise(sound_event::kModalAccepted, lock_.draws_content());
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "logout_question", 0};
}

UiAction WindowShell::submit_session_archive(std::uint64_t tab_id, std::uint64_t session_id, const char* event) {
    if (!archive_submit_(tab_id, session_id)) return {};
    (void)sounds_.raise(event, lock_.draws_content());
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "archive_session", 0};
}

UiAction WindowShell::request_session_archive(const TabState& tab) {
    if (!archive_target_ || !archive_submit_) return {};
    const auto target = archive_target_(tab.tab_id, std::exchange(archive_lit_, 0));
    close_tab_menu(tab.tab_id);
    if (!target || target->session_id == 0) return {};

    const auto draft = drafts_.find(target->session_id);
    const bool shown_dirty = tab.session_id == target->session_id &&
                             (tab.dirty || !tab.draft_text.empty());
    if (!target->dirty && !shown_dirty && (draft == drafts_.end() || !composer::unsent(draft->second))) {
        return submit_session_archive(tab.tab_id, target->session_id, sound_event::kSessionClosed);
    }

    const std::string name = target->label.empty() ? "new session" : target->label;
    pending_archive_ = PendingArchive{tab.tab_id, target->session_id,
                                     (target->clear ? "Clear " : "Archive ") + name + "?",
                                     target->label, target->clear};
    (void)sounds_.raise(sound_event::kQuestionShown, lock_.draws_content());
    return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "ask_archive_session", 0};
}

bool WindowShell::is_prompt_suppressed() const noexcept {
    if (archive_question_open() || disconnected_holds()) return true;
    if (active_tab_menu() != TabMenuKind::None || picker() != nullptr) return true;
    if (secrets_.is_open() && (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id())) {
        return true;
    }
    const WidgetTree& active_tree = (secrets_.is_open() && (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id()))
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

Status WindowShell::select_tab(std::uint64_t tab_id, double /*now_sec*/) {
    cancel_prompt_selection();
    const std::uint64_t previous = tabs_.active_tab_id();
    if (tabs_.active_tab_id() != tab_id) cancel_transcript_drag();
    Status s = tabs_.select_tab(tab_id);
    if (!s.is_ok()) return s;
    clear_composing_text();
    end_prompt_history();
    if (pending_archive_ && pending_archive_->tab_id != tab_id) pending_archive_.reset();
    if (pending_logout_ && pending_logout_->tab_id != tab_id) pending_logout_.reset();
    if (previous != tab_id && tab_menu_for(previous) == TabMenuKind::SessionMenu) close_tab_menu(previous);
    if (const TabState* tab = tabs_.find_tab(tab_id); previous != tab_id && tab != nullptr) {
        // Coming back to a session puts the caret at its draft's end.
        if (const auto draft = drafts_.find(tab->session_id); draft != drafts_.end())
            draft->second.caret = draft->second.selection_anchor = draft->second.text.size();
    }
    if (previous != tab_id) chosen_since_frame_ = true;
    if (previous != tab_id && renderer_.prompt_widget_id() != kInvalidNode) {
        renderer_.set_focused_widget_id(kInvalidNode);
    }
    if (transcript_find_tab_ != tabs_.active_tab_id()) transcript_find_.reset();
    // The person's selection moved: none for the tab already selected, nor when the one selected before is gone (closed:
    // its own cue spoke on the press).
    if (previous != tab_id && tabs_.find_tab(previous) != nullptr) {
        (void)sounds_.raise(sound_event::kTabSelected, lock_.draws_content());
    }
    return Status::ok();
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
    prompt_recall_.observe(prompt_place());     // with another session in front, what was recalled is that prompt's draft
    return Status::ok();
}

const std::vector<std::uint64_t>* WindowShell::tab_sessions(std::uint64_t tab_id) const noexcept {
    const auto it = tab_sessions_.find(tab_id);
    return it == tab_sessions_.end() ? nullptr : &it->second;
}

Status WindowShell::select_session(std::uint64_t tab_id, std::uint64_t session_id, double /*now_sec*/) {
    TabState* tab = tabs_.find_tab_mut(tab_id);
    const auto* sessions = tab_sessions(tab_id);
    if (tab == nullptr || sessions == nullptr ||
        std::find(sessions->begin(), sessions->end(), session_id) == sessions->end()) {
        return Status::not_found("session is not in this AI tab's live roster");
    }
    // Before the pick is carried out: whether a cue is heard goes by the conversation it was made in (/quiet).
    (void)sounds_.raise(sound_event::kSessionPicked, lock_.draws_content());
    if (tab_menu_for(tab_id) == TabMenuKind::SessionMenu) close_tab_menu(tab_id);
    if (tab->session_id != session_id) {
        tab->session_id = session_id;
        tab->working_agents = 0;
        tab->unread_count = 0;
        prompt_recall_.observe(prompt_place());
    }
    return Status::ok();
}

Status WindowShell::step_session(std::uint64_t tab_id, int direction, double /*now_sec*/, bool wrap) {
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
    if (menu == TabMenuKind::None) {
        (void)sounds_.raise(sound_event::kSessionMenuOpened, lock_.draws_content());
    } else if (next != pending) {   // a menu a click opened has no row lit until now
        (void)sounds_.raise(sound_event::kSessionMenuMoved, lock_.draws_content());
    }
    return Status::ok();
}

std::uint64_t WindowShell::pending_session(std::uint64_t tab_id) const noexcept {
    const auto it = pending_sessions_.find(tab_id);
    return it == pending_sessions_.end() ? 0 : it->second;
}

Status WindowShell::commit_session_selection(std::uint64_t tab_id, double now_sec) {
    if (tabs_.active_tab_id() != tab_id || tab_menu_for(tab_id) != TabMenuKind::SessionMenu) {
        return Status::refused("session selection requires the active session menu");
    }
    const auto pending = pending_session(tab_id);
    if (pending == 0) {
        close_tab_menu(tab_id);     // opened by a click, and no row lit: nothing is picked, and nothing plays
        return Status::ok();
    }
    return select_session(tab_id, pending, now_sec);
}

bool WindowShell::in_a_tab(std::uint64_t session) const {
    const auto& tabs = tabs_.tabs();
    return std::any_of(tabs.begin(), tabs.end(), [&](const TabState& tab) {
        const auto* others = tab_sessions(tab.tab_id);
        return tab.session_id == session ||
            (others != nullptr && std::find(others->begin(), others->end(), session) != others->end());
    });
}

void WindowShell::keep_problem_lines() {
    problem_lines_.keep([this](std::uint64_t session) { return in_a_tab(session); });
}

void WindowShell::drop_files_of_no_tab() {
    for (const auto& tab : tabs_.tabs()) {
        had_in_tab_.insert(tab.session_id);
        if (const auto* others = tab_sessions(tab.tab_id)) had_in_tab_.insert(others->begin(), others->end());
    }
    for (auto& [session, draft] : drafts_) {
        if (draft.quoted_images.empty() || in_a_tab(session) || had_in_tab_.count(session) == 0) continue;
        (void)composer::take_images(draft, [](const QuotedImageRef&) { return true; });
        ++composer_revision_;
    }
}

Status WindowShell::close_tab(std::uint64_t tab_id, double /*now_sec*/) {
    // Before the close, which selects another tab: whether it is heard goes by the one selected on the press (/quiet).
    if (const TabState* tab = tabs_.find_tab(tab_id); tab != nullptr && tab->closable) {
        (void)sounds_.raise(sound_event::kTabClosed, lock_.draws_content());
    }
    Status s = tabs_.close_tab(tab_id);
    if (!s.is_ok()) return s;
    end_prompt_history();
    if (pending_archive_ && pending_archive_->tab_id == tab_id) pending_archive_.reset();
    if (pending_logout_ && pending_logout_->tab_id == tab_id) pending_logout_.reset();
    close_tab_menu(tab_id);
    tab_sessions_.erase(tab_id);
    keep_problem_lines();
    if (transcript_find_tab_ != tabs_.active_tab_id()) transcript_find_.reset();
    return Status::ok();
}

Status WindowShell::undo_close_tab(double /*now_sec*/, std::uint64_t* out_id) {
    Status s = tabs_.undo_close_tab(out_id);
    if (!s.is_ok()) return s;
    end_prompt_history();
    (void)sounds_.raise(sound_event::kTabSelected, lock_.draws_content());   // the tab that came back is the selected one
    return Status::ok();
}

void WindowShell::sync_from_engine(sync::WindowSync& win,
                                   sync::LinkPhase link_phase,
                                   std::uint64_t heard_ms_ago,
                                   double dt_sec,
                                   const AnimationPolicy& anim) {
    for (auto it = tab_sessions_.begin(); it != tab_sessions_.end();) {
        if (tabs_.find_tab(it->first) == nullptr) {
            close_tab_menu(it->first);
            it = tab_sessions_.erase(it);
        } else {
            ++it;
        }
    }
    ++sync_pass_;
    const std::uint64_t mark = win.catch_up_mark();
    const ResponsiveMetrics metrics = responsive_metrics();
    session_menu_link_phase_ = link_phase;
    session_menu_heard_ms_ago_ = heard_ms_ago;
    for (const TabState& t : tabs_.tabs()) {
        if (t.group == TabGroup::Ai && t.session_id != 0) {
            KnightRiderBar& bar = cursor_for_session(t.session_id);
            bar.set_layout_policy(metrics.scanner_share_percent, metrics.person_bubble_max_percent);
            bar.set_row_width(metrics.panel_width, metrics.zoom_k);
            // What the state heard says, and over its idle a prompt just sent (v1.0.80 cursorShown).
            auto& pressed = pressed_[t.session_id];
            if (!pressed.empty()) pressed.hear(sync::read_prompts_applied(win, t.session_id));
            std::uint32_t agents = 0;
            const auto served = sync::replicated_cursor_of(win, t.session_id, link_phase, heard_ms_ago, &agents);
            bar.apply_sync_cursor(pressed.shown(served), agents);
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
            } else {
                meters_.erase(t.session_id);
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
            // A prompt that shows has the send's sound, unless this window sent it: its press had it (v1.0.80
            // src/frame_host.cpp pollLink). Only one that comes while the session shows and the link holds: what is there
            // when a tab turns to a session, or the link comes back, is no news.
            auto& shown = shown_prompts_[t.session_id];
            const bool news = shown.heard + 1 == sync_pass_ && shown.mark == mark;
            if (link_phase == sync::LinkPhase::Connected && (mark & 1u) == 0) shown.heard = sync_pass_;
            shown.mark = mark;
            hear_transcript(win, t.session_id, shown, news);
        }
    }
    images_.sync_with_window(win);
    ++frame_counter_;
}

// The shell's own copy of a session's transcript, brought to what the window holds now: only what changed is read, and what
// stood stands.
void WindowShell::hear_transcript(const sync::WindowSync& win, std::uint64_t session_id, ShownPrompts& shown, bool news) {
    auto& synced = synced_transcripts_[session_id];
    sync::TranscriptFollower::Change change;
    const auto seen = synced.follower.look(win, session_id, change);
    if (seen == sync::TranscriptFollower::Seen::None) {
        if (synced.held) {
            shown.count = 0;
            if (auto it = transcripts_.find(session_id); it != transcripts_.end()) it->second.clear();
        }
        synced = SyncedTranscript{};
        return;
    }
    if (seen != sync::TranscriptFollower::Seen::Changed) return;
    const auto prompts_in = [](const std::vector<sync::SyncedTranscriptEntry>& entries) {
        return static_cast<std::size_t>(std::count_if(entries.begin(), entries.end(), [](const auto& e) {
            return e.kind == sync::SyncedTranscriptKind::Person && !e.peer;
        }));
    };
    auto& own = transcripts_[session_id];
    // Older entries come in pages: they are put in front once they are all here, the whole read once more for it.
    synced.older = !change.whole && (synced.older || !change.older.empty());
    if (!change.whole) {
        synced.older_prompts += prompts_in(change.older);
        std::vector<std::string> texts;
        std::vector<std::uint64_t> numbers;
        for (const auto& e : change.older) {
            if (e.kind != sync::SyncedTranscriptKind::Person || e.text.empty()) continue;
            texts.push_back(e.text);
            numbers.push_back(e.entry_seq);
        }
        synced.prompt_numbers.insert(synced.prompt_numbers.begin(), numbers.begin(), numbers.end());
        synced.older_entries += change.older.size();
        synced.older_texts.insert(synced.older_texts.begin(), std::make_move_iterator(texts.begin()), std::make_move_iterator(texts.end()));
    }
    if (!change.whole && (own.committed_entries().size() < synced.entries || (synced.older && win.history_first(session_id) == 1))) {
        synced.follower.forget();
        if (synced.follower.look(win, session_id, change) != sync::TranscriptFollower::Seen::Changed) return;
    }
    const std::size_t older = change.whole ? synced.older_entries : 0;
    if (change.whole) {
        shown.count += synced.older_prompts;        // no news: they were said before the window was there
        synced = SyncedTranscript{std::move(synced.follower)};
    }
    const std::uint64_t open_turn = change.open_turn_id;
    SessionTranscript next = SessionTranscript::continuing(synced.next_id);
    const auto append = [&](const sync::SyncedTranscriptEntry& e) {
        switch (e.kind) {
            case sync::SyncedTranscriptKind::Person:
                next.append_person_message(e.text);
                break;
            case sync::SyncedTranscriptKind::Ai:
                if (e.sealed) {
                    next.append_sealed_ai(e.turn_id != 0 ? e.turn_id : 1u, e.text, e.continues);
                } else {
                    const std::uint64_t tid = open_turn != 0 ? open_turn : (e.turn_id != 0 ? e.turn_id : 1u);
                    next.begin_ai_turn(tid);
                    next.append_streaming_ai(tid, e.text);
                }
                break;
            case sync::SyncedTranscriptKind::CommandNotice:
                // The plain sentence; its technical detail is one click away, not in the line.
                next.append_command_notice(
                    e.detail_start > 1 ? e.text.substr(0, e.text.find_last_not_of('\n', e.detail_start - 1) + 1) : e.text, e.answer);
                break;
            case sync::SyncedTranscriptKind::Tool:
                next.append_tool_line(e.text, e.peer);
                break;
            case sync::SyncedTranscriptKind::Bus:
                next.append_bus_message(e.text, e.peer);
                break;
        }
    };
    const std::size_t base = synced.entries;
    for (const auto& e : change.newer) append(e);
    synced.held = true;
    synced.entries = base + next.committed_entries().size();
    synced.next_id = next.next_id();
    synced.prompts += prompts_in(change.newer);
    for (const auto& e : change.newer)
        if (e.kind == sync::SyncedTranscriptKind::Person && !e.text.empty()) synced.prompt_numbers.push_back(e.entry_seq);
    for (const auto& e : change.tail) append(e);
    const std::size_t prompts = synced.prompts + prompts_in(change.tail);
    for (; shown.count < prompts; ++shown.count) {
        if (shown.own != 0) --shown.own;
        else if (news) (void)sounds_.raise(sound_event::kPromptShown, lock_.draws_content());
    }
    shown.count = prompts;      // fewer: the conversation was cleared
    if (open_turn != 0 && !next.has_open_turn()) next.begin_ai_turn(open_turn);
    own.adopt_synced_content(std::move(next), base, older);
    own.set_session_id(session_id);
}

void WindowShell::press_prompt(std::uint64_t session_id, std::uint64_t id) {
    auto& pressed = pressed_[session_id];
    pressed.press(id);
    // On the press, not at the next state heard.
    auto& bar = cursor_for_session(session_id);
    const auto& state = bar.state();
    bar.apply_sync_cursor(pressed.shown(state.cursor_state), std::max(1u, state.requested_agents), true);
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
    cancel_prompt_selection();
    pending_archive_.reset();
    pending_logout_.reset();
    cancel_transcript_drag();
    if (auth_) auth_->cancel();
    lock_.relock(why);
}

void WindowShell::tick_lock(double now_sec) {
    lock_.tick(now_sec);
    if (lock_.draws_content()) return;
    pending_archive_.reset();
    pending_logout_.reset();
    cancel_prompt_selection();
    cancel_transcript_drag();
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
    const auto& tab_rects = rendered_tab_strip_.tabs;
    const auto anchor = std::find_if(tab_rects.begin(), tab_rects.end(),
                                     [tab_id](const TabRect& rect) { return rect.tab_id == tab_id; });
    if (ids == nullptr || ids->empty() || tab == nullptr || anchor == tab_rects.end()) return;

    const float x = anchor->x;
    const float y = anchor->y + anchor->h + kSessionMenuGap;
    const float available = metrics.viewport_w - safe_.right - x - kSessionMenuGap;
    const float below_anchor = metrics.viewport_h - safe_.bottom - y;
    if (available <= 0.0f || below_anchor <= 0.0f) return;

    rendered_menu_tab_ = tab_id;
    auto& rows = session_menu_overlay_.rows;
    const auto visible_rows = static_cast<std::size_t>(std::ceil(below_anchor / kSessionMenuRowHeight));
    rows.resize(std::min(ids->size(), visible_rows));
    float widest = anchor->w;
    const auto pending = pending_session(tab_id);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto& row = rows[i];
        row.session_id = (*ids)[i];
        row.label = replica ? session_menu_label(*replica, row.session_id, unnamed) : std::string(unnamed);
        widest = std::max(widest, static_cast<float>(session_label_columns(row.label)) * kSessionLabelCell + kSessionMenuLabelInsets);
        row.selected = row.session_id == tab->session_id;
        row.highlighted = row.session_id == pending;
        row.cursor = replica ? session_light(*replica, row.session_id) : sync::CursorLook::Grey;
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

sync::CursorLook WindowShell::session_light(const sync::WindowSync& replica, std::uint64_t session_id) const {
    auto state = sync::replicated_cursor_of(replica, session_id, session_menu_link_phase_, session_menu_heard_ms_ago_);
    // The shown session's light is the one its cursor shows now, a prompt just pressed with it (v1.0.80
    // src/frame_host.cpp sessionList). No cursor at rest (out of credits) is the idle light here, never red.
    const auto* tab = tabs_.active_tab();
    const auto pressed = pressed_.find(session_id);
    if (tab != nullptr && tab->session_id == session_id && pressed != pressed_.end()) state = pressed->second.shown(state);
    const auto look = sync::cursor_look(state);
    return look != sync::CursorLook::None ? look : sync::CursorLook::Grey;
}

const SessionMenuRow* WindowShell::session_menu_row_at(float px, float py) const noexcept {
    if (rendered_menu_tab_ != tabs_.active_tab_id() || active_tab_menu() != TabMenuKind::SessionMenu ||
        !session_menu_overlay_.bounds.contains(px, py)) return nullptr;
    const auto index = static_cast<std::size_t>((py - session_menu_overlay_.bounds.y) / kSessionMenuRowHeight);
    return index < session_menu_overlay_.rows.size() ? &session_menu_overlay_.rows[index] : nullptr;
}

UiAction WindowShell::click_native_tab(float px, float py, double now_sec) {
    if (!native_tab_strip_drawn_ || is_prompt_suppressed() ||
        px >= responsive_metrics().viewport_w - safe_.right) return {};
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
    return click_active_tab(now_sec);
}

bool WindowShell::tab_header_input_clear() const noexcept {
    const bool secret_on_active = secrets_.is_open() &&
                                  (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id());
    const TabMenuKind menu = active_tab_menu();
    return lock_.draws_content() && (painter_cards_ || (!secret_on_active && !archive_question_open() && !logout_question_open())) &&
           (picker() != nullptr || (menus_painted_ && menu == TabMenuKind::SessionMenu) ||
            (menu == TabMenuKind::None && !renderer_.has_open_menu_or_popup(live_tree_)));
}

bool WindowShell::hand_menu_open() const noexcept {
    const TabMenuKind menu = active_tab_menu();
    if (menus_painted_ && menu == TabMenuKind::SessionMenu) return false;
    return menu != TabMenuKind::None || renderer_.has_open_menu_or_popup(live_tree_);
}

bool WindowShell::header_input(double now_sec, HeaderInput what) {
    if (what == HeaderInput::Passing) {
        tick_lock(now_sec);
        return lock_.draws_content();
    }
    if (lock_.draws_content() && lock_.input(now_sec)) return true;
    if (what == HeaderInput::Press) {
        pending_archive_.reset();
        pending_logout_.reset();
        (void)request_unlock(now_sec);
    }
    return false;
}

UiAction WindowShell::click_active_tab(double now_sec) {
    (void)now_sec;
    const auto active = tabs_.active_tab_id();
    const auto* ids = tab_sessions(active);
    if (form_factor_ == FormFactor::Desktop && ids && ids->size() >= 2 &&
        open_tab_menu(active, TabMenuKind::SessionMenu).is_ok()) {
        (void)sounds_.raise(sound_event::kSessionMenuOpened, lock_.draws_content());
        return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "session.open", 0};
    }
    return {};
}

void WindowShell::move_session_menu_pointer(float px, float py, bool press) {
    if (!lock_.draws_content()) return;
    if (const auto* row = session_menu_row_at(px, py)) {
        const auto active = tabs_.active_tab_id();
        const auto* ids = tab_sessions(active);
        if (ids && std::find(ids->begin(), ids->end(), row->session_id) != ids->end()) {
            const bool moved = row->session_id != pending_session(active);
            pending_sessions_[active] = row->session_id;
            // A press lights its row in silence: its lift is the pick, which has the cue.
            if (moved && !press) (void)sounds_.raise(sound_event::kSessionMenuMoved, lock_.draws_content());
        }
    }
}

void WindowShell::release_session_menu_pointer(float px, float py, double now_sec) {
    const auto pressed = std::exchange(pressed_menu_session_, 0);
    if (pressed == 0 || !lock_.input(now_sec)) return;
    if (const auto* row = session_menu_row_at(px, py); row && row->session_id == pressed) {
        (void)select_session(tabs_.active_tab_id(), pressed, now_sec);
    }
}

RenderedFrame WindowShell::render_active_frame(std::uint64_t anim_step, const sync::WindowSync* session_replica,
                                                std::string_view unnamed_session, bool show_native_tabs) {
    if (composing_session_ != 0 && focused_composer_session() != composing_session_) clear_composing_text();
    const ResponsiveMetrics m = responsive_metrics();
    // The painter's card is its own: here the page is drawn as if nothing were over it.
    const bool secret_on_active = !painter_cards_ && secrets_.is_open() &&
                                  (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id());
    WidgetTree& active_tree = secret_on_active ? overlay_tree_ : live_tree_;
    rendered_tab_id_ = tabs_.active_tab_id();
    chosen_since_frame_ = false;
    sync_active_draft_to_tree(active_tree);
    const TabState* tab = tabs_.active_tab();
    if (!tab || transcript_find_tab_ != tab->tab_id || transcript_find_session_ != tab->session_id) {
        transcript_find_.reset();
    }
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
        }
    }
    if (secret_on_active) {
        renderer_.set_active_modal_id(secret_modal_id_);
        pending_archive_.reset();
        pending_logout_.reset();
        if (active_tab_menu() == TabMenuKind::SessionMenu) close_tab_menu();
    }
    // Held, the prompt has no caret, as under a menu.
    renderer_.set_active_menu_open(active_tab_menu() != TabMenuKind::None || secret_on_active || disconnected_holds() ||
                                   picker() != nullptr);
    rendered_menu_tab_ = 0;
    const bool show_session_menu = lock_.draws_content() && !menus_painted_ &&
                                   active_tab_menu() == TabMenuKind::SessionMenu;
    native_tab_strip_drawn_ = lock_.draws_content() && show_native_tabs && m.show_tab_strip;
    if (native_tab_strip_drawn_ || show_session_menu) {
        rendered_tab_strip_ = tabs_.compute_layout(chrome_, m.viewport_w, safe_, form_factor_);
    }
    if (show_session_menu) {
        layout_session_menu(m, session_replica, unnamed_session);
    }
    const auto question = archive_question_open() && !painter_cards_ ? std::optional<QuestionOverlay>(archive_question(m))
                                            : logout_question_open() && !painter_cards_ ? std::optional<QuestionOverlay>(logout_question(m))
                                                                                        : std::nullopt;
    const auto* banner = status_banner_for_tab(tabs_.active_tab_id());
    const NativeTabStrip strip{rendered_tab_strip_, tabs_, chrome_.tab_style};
    const auto frame = renderer_.render_frame(active_tree, diagnostics_.data(), diagnostics_.size(), lock_, m, anim_step,
                                  question ? &*question : nullptr,
                                  rendered_menu_tab_ ? &session_menu_overlay_ : nullptr,
                                  native_tab_strip_drawn_ ? &strip : nullptr,
                                  banner ? std::string_view(banner->summary) : std::string_view{},
                                  banner && banner->severity == SessionStatusSeverity::Error);
    painted_transcript_session_ = !secret_on_active && !frame.content_blanked && transcript != nullptr
                                      ? tab->session_id
                                      : 0;
    // The header is shown and nothing covers it: no lock screen, no blanked content, no secret dialog, no question
    // scrim. Whether the hand-drawn strip would show (show_tab_strip) is not asked: the game says what the header is.
    // A menu or popup keeps it shown; input is gated live (tab_header_input_clear).
    tab_header_shown_ = show_native_tabs && lock_.draws_content() && !frame.locked && !frame.content_blanked &&
                        !secret_on_active && !question;
    return frame;
}

bool WindowShell::scroll_transcript_at(float x, float y, float delta_y, double now_sec) {
    if (archive_question_open() || logout_question_open() || active_tab_menu() != TabMenuKind::None ||
        !std::isfinite(delta_y) || delta_y == 0.0f || !lock_.draws_content() ||
        painted_transcript_session_ == 0 || is_prompt_suppressed()) {
        return false;
    }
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
    if (archive_question_open() || logout_question_open() || active_tab_menu() != TabMenuKind::None ||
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
    if (!bundle.has_content || !write_text(bundle.plain_text)) return false;
    (void)sounds_.raise(sound_event::kCopied, lock_.draws_content());
    return true;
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
    if (archive_question_open()) {
        if (archive_question(responsive_metrics()).card.contains(px, py)) return {};
        pending_archive_.reset();
        (void)sounds_.raise(sound_event::kModalCancelled, lock_.draws_content());
        return UiAction{UiActionKind::DismissModal, kInvalidNode, "archive_session_cancelled", 0};
    }
    if (logout_question_open()) {
        if (logout_question(responsive_metrics()).card.contains(px, py)) return {};
        pending_logout_.reset();
        (void)sounds_.raise(sound_event::kModalCancelled, lock_.draws_content());
        return UiAction{UiActionKind::DismissModal, kInvalidNode, "logout_question_cancelled", 0};
    }
    if (active_tab_menu() == TabMenuKind::SessionMenu) {
        if (const auto* row = session_menu_row_at(px, py)) {
            const auto sid = row->session_id;
            if (wait_for_session_release) {
                move_session_menu_pointer(px, py, true);
                pressed_menu_session_ = sid;
                return {};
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
    if (secrets_.is_open() && (secrets_.card().tab_id == 0 || secrets_.card().tab_id == tabs_.active_tab_id())) {
        // Typed or pasted, it is the dialog's alone, and goes nowhere else whatever of it the dialog refuses.
        (void)secrets_.insert_text(text);
        refresh_secret_overlay();
        return true;
    }
    if (insert_transcript_find_text(text)) return true;
    const auto sid = focused_composer_session();
    if (sid == 0) return false;
    end_prompt_history();
    auto& draft = draft_for_session(sid);
    // What the prompt has no room for is left out (v1.0.80 src/frame_host.cpp, at promptCut), the selection it replaces counted.
    const std::size_t selected = std::max(draft.caret, draft.selection_anchor) - std::min(draft.caret, draft.selection_anchor);
    const std::size_t left = draft.text.size() - std::min(selected, draft.text.size());
    const std::string_view kept = cut_to_room(text, left < kPromptBytes ? kPromptBytes - left : 0);
    if (!kept.empty()) draft_edit::replace_selection(draft.text, draft.caret, draft.selection_anchor, kept);
    if (kept.size() != text.size()) prompt_was_cut(sid, text.size(), kept.size());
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
    prompt_recall_.end();
}

namespace {
constexpr unsigned kAheadBits = 16;
}

std::uint64_t WindowShell::prompt_history_position(std::uint64_t session_id) const {
    std::size_t count = 0;
    if (const auto* transcript = find_transcript_for_session(session_id)) {
        for (const auto& entry : transcript->committed_entries()) {
            if (entry.kind == TranscriptEntryKind::Person && !entry.text.empty()) ++count;
        }
    }
    std::uint64_t through = 0;      // the newest prompt before the command, by the server's number: older pages do not change it
    if (const auto synced = synced_transcripts_.find(session_id); synced != synced_transcripts_.end()) {
        const auto& numbers = synced->second.prompt_numbers;
        count += synced->second.older_texts.size();
        count -= std::min(count, numbers.size());
        if (!numbers.empty()) through = numbers.back();
    }
    const auto queue = prompt_queues_.find(session_id);
    if (queue != prompt_queues_.end()) count += queue->second.prompts.size();
    // And how many more were ahead of it, which had none yet (v1 src/prompt_history.h PromptCommands::Position).
    return (through << kAheadBits) | std::min<std::uint64_t>(count, (std::uint64_t{1} << kAheadBits) - 1);
}

std::size_t WindowShell::prompts_before(std::uint64_t session_id, std::uint64_t position) const {
    std::size_t seen = 0;
    if (const auto synced = synced_transcripts_.find(session_id); synced != synced_transcripts_.end()) {
        const auto& numbers = synced->second.prompt_numbers;
        seen = static_cast<std::size_t>(std::upper_bound(numbers.begin(), numbers.end(), position >> kAheadBits) - numbers.begin());
    }
    return seen + static_cast<std::size_t>(position & ((std::uint64_t{1} << kAheadBits) - 1));
}

void WindowShell::remember_slash_submission(std::uint64_t session_id, std::uint64_t position, std::string text, std::string echo) {
    slash_submissions_[session_id].push_back({position, std::move(text), std::move(echo)});
}

std::vector<std::string> WindowShell::prompt_history(std::uint64_t session_id) const {
    std::vector<std::string_view> prompts;
    if (const auto synced = synced_transcripts_.find(session_id); synced != synced_transcripts_.end())
        prompts.assign(synced->second.older_texts.begin(), synced->second.older_texts.end());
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
            const auto at = std::min(prompts_before(session_id, command.position), prompts.size());
            commands.emplace(at, command.text);
            // A goal shows as its words alone: what is brought back is what was typed (v1 src/prompt_history.h).
            if (!command.echo.empty() && at < prompts.size() && prompts[at] == command.echo) prompts[at] = {};
        }
    }
    std::vector<std::string> newest_first;
    const auto add = [&](std::string_view text) {
        if (!text.empty() && (newest_first.empty() || newest_first.back() != text)) newest_first.emplace_back(text);
    };
    auto command = commands.rbegin();
    for (std::size_t i = prompts.size();; --i) {
        while (command != commands.rend() && command->first == i) add((command++)->second);
        if (i == 0) break;
        add(prompts[i - 1]);
    }
    return newest_first;
}

bool WindowShell::recall_prompt(bool older) {
    KeyEvent key{};
    key.key = older ? KeyCode::Up : KeyCode::Down;
    return route_prompt_history(key);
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
    const auto draft = drafts_.find(tab->session_id);
    // A quote waiting is a draft too, though it has no words of its own. An image is not: it stands beside the prompt.
    if (draft != drafts_.end() && !draft->second.quoted_text_blocks.empty()) {
        end_prompt_history();
        return false;
    }
    const auto step = prompt_recall_.key(older ? PromptHistory::Key::Older : PromptHistory::Key::Newer, prompt_place(),
                                         prompt_history(tab->session_id));
    if (step.changed) {
        auto& current = draft_for_session(tab->session_id);
        current.text = step.draft;
        current.selection_anchor = current.caret = current.text.size();
    }
    return step.taken;
}

PromptHistory::Place WindowShell::prompt_place() const {
    PromptHistory::Place at;
    const TabState* tab = tabs_.find_tab(tabs_.active_tab_id());
    if (tab == nullptr) return at;
    at.tab = tab->tab_id;
    at.session = tab->session_id;
    if (const auto draft = drafts_.find(tab->session_id); draft != drafts_.end()) {
        at.draft = draft->second.text;
        at.caretAtEnd = draft->second.caret == at.draft.size() && !draft->second.has_selection();
    }
    return at;
}

void WindowShell::observe_prompt() { prompt_recall_.observe(prompt_place()); }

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

bool WindowShell::transcript_find_open() const noexcept {
    const TabState* tab = tabs_.active_tab();
    return transcript_find_ && tab && transcript_find_tab_ == tab->tab_id &&
           transcript_find_session_ == tab->session_id && lock_.draws_content();
}

bool WindowShell::insert_transcript_find_text(std::string_view text) {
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
    if (ev.key == KeyCode::Escape) end_prompt_history();
    if (!lock_.draws_content() || !lock_.input(now_sec)) {
        pending_archive_.reset();
        end_prompt_history();
        if (ev.key == KeyCode::Enter || ev.key == KeyCode::Space) {
            (void)request_unlock(now_sec);
        }
        return UiAction{UiActionKind::BlockedWhileLocked, kInvalidNode, {}, 0};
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
    if (secret_on_active) pending_logout_.reset();
    if (archive_question_open()) {
        if (ev.repeated) return {};
        if (ev.key == KeyCode::Escape) {
            pending_archive_.reset();
            (void)sounds_.raise(sound_event::kModalCancelled, lock_.draws_content());
            return UiAction{UiActionKind::DismissModal, kInvalidNode, "archive_session_cancelled", 0};
        }
        if (ev.key != KeyCode::Enter || ev.super_or_cmd || ev.ctrl || ev.alt || ev.shift) return {};
        const auto asked = *pending_archive_;
        const auto target = archive_target_(asked.tab_id, asked.session_id);
        if (!target || target->session_id != asked.session_id) {
            pending_archive_.reset();
            return {};
        }
        // Another window can close this AI's other session while the question is open, so yes would clear what the
        // question said to archive. Ask again with the words that match now.
        if (target->clear != asked.clear) {
            const std::string name = target->label.empty() ? "new session" : target->label;
            pending_archive_ = PendingArchive{asked.tab_id, target->session_id,
                                             (target->clear ? "Clear " : "Archive ") + name + "?",
                                             target->label, target->clear};
            (void)sounds_.raise(sound_event::kQuestionShown, lock_.draws_content());
            return UiAction{UiActionKind::ActivateWidget, kInvalidNode, "ask_archive_session", 0};
        }
        pending_archive_.reset();
        return submit_session_archive(asked.tab_id, asked.session_id, sound_event::kQuestionAccepted);
    }
    if (logout_question_open()) {
        if (ev.repeated) return {};
        if (ev.key == KeyCode::Escape) {
            pending_logout_.reset();
            (void)sounds_.raise(sound_event::kModalCancelled, lock_.draws_content());
            return UiAction{UiActionKind::DismissModal, kInvalidNode, "logout_question_cancelled", 0};
        }
        if (ev.key != KeyCode::Enter || ev.super_or_cmd || ev.ctrl || ev.alt || ev.shift) return {};
        const std::uint64_t tab_id = pending_logout_->tab_id;
        const std::uint64_t session_id = pending_logout_->session_id;
        pending_logout_.reset();
        return submit_logout_question(tab_id, session_id);
    }
    if (active_tab_menu() != TabMenuKind::None) {
        if (ev.key == KeyCode::Escape) {
            if (active_tab_menu() == TabMenuKind::SessionMenu)
                (void)sounds_.raise(sound_event::kSessionMenuDismissed, lock_.draws_content());
            close_tab_menu();
            return UiAction{UiActionKind::DismissModal, kInvalidNode, "tab_menu_dismissed", 0};
        }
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
            if (tab->session_id == 0) {
                const auto* open = tab_sessions(tab->tab_id);
                if (open == nullptr || open->empty()) {
                    (void)close_tab(tab->tab_id, now_sec);
                    return {};
                }
            }
            return request_session_archive(*tab);
        }
        // A terminal closes by the window's own rules alone (scripts/views/window_rules.star), which may have the key unbound.
        if (tab != nullptr && tab->group == TabGroup::Terminal) return {};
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
    st.closed_tabs = tabs_.undo_tabs();     // the newest last
    if (st.closed_tabs.size() > kHandoverClosedTabs)
        st.closed_tabs.erase(st.closed_tabs.begin(), st.closed_tabs.end() - static_cast<std::ptrdiff_t>(kHandoverClosedTabs));
    // The window that comes next has the files too, as v1's drawing code had when it was replaced in a window that went on
    // (src/client_reload.h); where they are more than a handover takes, the words alone go: an update waits for that not to be
    // (UnifiedWindowEngine::holds_an_update), and the person's own /restart does not.
    st.session_drafts = drafts_;
    std::size_t image_bytes = 0;
    bool fits = true;
    for (const auto& [session, draft] : drafts_) {
        fits = fits && draft.quoted_images.size() <= kHandoverImages;
        for (const auto& image : draft.quoted_images) image_bytes += quoted_bytes(image).size();
    }
    fits = fits && image_bytes <= kHandoverImageBytes;
    for (auto at = st.session_drafts.begin(); at != st.session_drafts.end();) {
        leave_out_files(at->second, fits);
        // A prompt with nothing in it is left out: every session that showed has one.
        at = composer::unsent(at->second) ? std::next(at) : st.session_drafts.erase(at);
    }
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
        // What the server gives the next window again stays out: a handover is one message of 16 MB at the most, and a
        // conversation can be longer. This copy's scroll and unread mark go; the Prax window's own place is not kept, as in v1.
        const auto synced = synced_transcripts_.find(kv.first);
        const bool given_again = synced != synced_transcripts_.end() && synced->second.held;
        st.session_transcripts[kv.first] = kv.second.export_handover(!given_again);
    }
    st.session_credits = session_credits_;
    st.text_steps = text_steps_;
    st.tab_places = tab_places_;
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
    for (auto it = tab_menus_.begin(); it != tab_menus_.end();) {
        if (it->second == TabMenuKind::SessionMenu) it = tab_menus_.erase(it);
        else ++it;
    }
    for (auto& [session, draft] : st.session_drafts)
        for (auto& image : draft.quoted_images) take_as_file(image);
    restore_composer_drafts(std::move(st.session_drafts));
    selections_ = std::move(st.session_selections);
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
    transcript_find_.reset();
    cancel_transcript_drag();
    transcripts_.clear();
    for (const auto& kv : st.session_transcripts) {
        SessionTranscript tx;
        tx.restore_handover(kv.second);
        tx.set_session_id(kv.first);
        transcripts_.emplace(kv.first, std::move(tx));
    }
    session_credits_ = std::move(st.session_credits);
    // What the window before had, over what this one read from the disk as it opened.
    if (st.text_steps) text_steps_ = st.text_steps;
    if (!st.tab_places.empty()) tab_places_ = std::move(st.tab_places);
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

SessionTranscript& WindowShell::transcript_for_session(std::uint64_t session_id) {
    SessionTranscript& tx = transcripts_[session_id];
    tx.set_session_id(session_id);
    return tx;
}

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

    // An ended login and a stopped driver are the person's to act on, and are said before a delivery in doubt, which is then
    // in the detail.
    const bool doubt_first = status.uncertain_dispatch && !status.sign_in_held && !status.driver_down;
    if (doubt_first) {
        out.severity = SessionStatusSeverity::Warning;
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
    // The record's own code and message are then the delivery's.
    const std::string error_code = status.uncertain_dispatch ? std::string() : status.error_code;
    const std::string error_message = status.uncertain_dispatch ? std::string() : status.error_message;
    const auto append_doubt = [&] {
        if (!status.uncertain_dispatch) return;
        append_detail(status.error_message);
        if (!status.uncertain_request_id.empty()) append_detail("request=" + status.uncertain_request_id);
    };

    if (status.sign_in_held) {
        out.severity = SessionStatusSeverity::Warning;
        out.code = error_code.empty() ? "sign_in_held" : error_code;
        out.summary = "Sign-in required";
        append_detail(error_message.empty() ? "Driver is held waiting for account sign-in." : error_message);
        append_doubt();
        return out;
    }

    if (status.credits_out) {
        out.severity = SessionStatusSeverity::Warning;
        out.code = error_code.empty() ? "credits_out" : error_code;
        out.summary = "Account out of credits";
        append_detail(error_message.empty() ? "Waiting for account credits reset." : error_message);
        append_doubt();
        return out;
    }

    out.severity = SessionStatusSeverity::Error;
    out.code = error_code.empty() ? (status.driver_down ? "driver_down" : "turn_error") : error_code;
    out.summary = status.driver_down ? "Driver stopped" : "Turn failed";
    if (status.last_exit_status.has_value()) {
        out.summary += " (exit " + std::to_string(*status.last_exit_status) + ")";
    }
    append_detail(error_message.empty()
                      ? (status.driver_down ? "Driver process is not running." : "The last turn ended with an error.")
                      : error_message);
    append_doubt();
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
        }
    }
}

}  // namespace nexus::app::window
