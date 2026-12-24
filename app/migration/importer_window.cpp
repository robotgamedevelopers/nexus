// The window kind (row 5.3; docs/design/import-decisions.md, kinds 13 and 14): what the person had typed and not sent, the
// order of his tabs, the tab he was in and the size of his text, from v1's window directory (V1Source::client()) into the
// files the v2 window reads at the top of its state directory (engine.cpp run_window).
//
// Where v1 keeps them (v1.0.80 src/tab_order.h): tab-layout.json (every tab in order and the selected one) and, for a
// window that never wrote it, tab-order.txt and selected-tab.txt; text-scale.txt; composers.txt (each AI tab's held message
// and draft) and kept-drafts.txt (the drafts of AIs without a tab), both by the server the window is linked to and the AI.
//
// What maps to what:
//   l6-composers.bin         a draft for each AI's continuing session, which is the one its tab shows: the held message, the
//     (composer_checkpoint.h  draft, then the kept draft, those there are, a blank line between (v1's own join, kKeptJoin);
//      ComposerCheckpoint)    the caret at the end. Nothing is ever sent by it.
//   l6-roster-selection.bin  the selected AI and its continuing session. Any other tab selected (the sprint tab, a
//     (roster_selection.h)    terminal): no file, and v2 opens where it does by itself.
//   tab-order.txt            the AIs in their order, in v1's own form, which v2's window reads (rowan/v2-port-w8,
//                             app/engine/tab_order.h). Until that is in, nothing does: a notice.
//   text-scale.txt           the steps, in v1's own form. Nothing in v2 reads it yet: a notice.
//   not carried            v1's primary conversation (the installing AI's, no AI of the roster): its place, its selection and
//                             its unsent text are a notice.
//   dropped, by decision     terminals, hide mode, the sounds: named in one notice when there are any.
// A window that is still open goes on writing these files with v1's server stopped: the receipt names the directory they were
// read in (note window_dir), and the gate says which have changed since (importer_gate.cpp). v1 leaves a file it cannot read
// as it is and starts without it; so does the import, with a notice. No text the person
// typed is in a notice.
#include "importer.h"
#include "importer_v1_state.h"
#include "v1_json.h"

#include "../store/codec.h"

#include "v1_parsers.h"

#include <algorithm>
#include <map>
#include <set>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "window";
constexpr std::string_view kPrimaryTab = "primary";  // src/tab_order.cpp keyOf
// composer_checkpoint.h: "NCP1", and the most its reader takes.
constexpr std::uint32_t kComposerFormat = 0x3150434Eu;
constexpr std::size_t kComposerMaxBytes = 64u * 1024u * 1024u;

std::string plural(std::size_t n, const std::string& one, const std::string& many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

class WindowKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        files_.clear();
        notices_.clear();
        dir_.clear();
        primary_ = false;
        count_ = 0;
        V1Source* client = v1.client();
        if (client == nullptr) {
            notices_.push_back("v1's window directory was not given (--client), so unsent text, the order of the tabs, the "
                               "selected tab and the text size are not carried");
            return Status::Ok();
        }
        dir_ = client->root();
        // The conversation an AI's tab shows: its lowest-numbered open one on its default instance, which the sessions kind
        // makes the bus's continuing session.
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        std::map<std::string, std::uint64_t> session_of;
        for (const auto& [id, s] : store.sessions) {
            if (!s.info.closed && !s.info.archived && v2_instance(s.info.instance) == "local") {
                session_of.emplace(s.info.ai_name, id);
            }
        }
        if (const Status st = read_tabs(*client, session_of); !st.ok()) return st;
        if (const Status st = read_scale(*client); !st.ok()) return st;
        if (const Status st = read_drafts(*client, session_of); !st.ok()) return st;
        if (primary_) {
            notices_.push_back("v1's primary conversation, the installing AI's own, is no AI of the roster and has no tab in v2's "
                               "window: its place among the tabs, its selection and its unsent text, where it had them, are "
                               "not carried, and are still in v1's files");
        }
        return name_dropped(*client);
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "<file>\n<length>\n<bytes>" for each file written, in order. Count: the drafts, and one for
        // each of the other files.
        std::string summed;
        for (const auto& [name, bytes] : files_) {
            if (const Status st = v2.write_file(name, bytes); !st.ok()) return st;
            summed += name + "\n" + std::to_string(bytes.size()) + "\n" + bytes;
        }
        tally_ = KindTally{count_, sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }
    std::vector<std::string> notes() const override {
        return dir_.empty() ? std::vector<std::string>{} : std::vector<std::string>{std::string(kV1WindowDirNote) + "\t" + dir_};
    }

private:
    // A file of v1's window: Ok with `text` when it is there and `parse` takes it; a notice when it is there and does not.
    template <typename Parse>
    Status take(V1Source& client, const char* rel, bool& good, Parse parse) {
        good = false;
        std::string text;
        bool exists = false;
        if (const Status st = client.read_file(rel, text, exists); !st.ok()) return st;
        if (!exists) return Status::Ok();
        if (const Status st = parse(text); !st.ok()) {
            notices_.push_back(std::string("v1's ") + rel + " does not read, so it is not carried: " + st.message);
            return Status::Ok();
        }
        good = true;
        return Status::Ok();
    }

    // What v1's own reader asks of a layout (src/tab_order.cpp parseLayout) and parse_v1_tab_layout_json does not: else v1
    // takes the older files.
    static Status as_v1_reads(const std::string& text, const V1ClientHomeState& home) {
        const Status bad = Status::Corrupt("it is not a layout v1 takes");
        JsonValue doc;
        if (const Status st = parse_json(text, doc); !st.ok()) return st;
        const JsonValue* version = doc.find("version");
        const JsonValue* tabs = doc.find("tabs");
        if (version == nullptr || !version->is_int() || version->i != 1 || tabs == nullptr || !tabs->is_array() ||
            doc.find("selected") == nullptr) {
            return bad;
        }
        if (std::any_of(tabs->arr.begin(), tabs->arr.end(), [](const JsonValue& t) { return !t.is_array(); })) return bad;
        std::set<std::string> seen;
        for (const V1LayoutTab& tab : home.layout_tabs) {
            const auto colon = tab.key.find(':');
            const std::string sort = tab.key.substr(0, colon), of = colon == std::string::npos ? "" : tab.key.substr(colon + 1);
            if (!seen.insert(sort == "friend" ? "ai:" + of : tab.key).second) return bad;
            if (sort == "terminal" || sort == "extension") {
                if (of.empty() || of.size() > 20 || of[0] == '0' || of.find_first_not_of("0123456789") != std::string::npos ||
                    (sort == "extension" && tab.detail.empty())) {
                    return bad;
                }
            } else if (!(tab.key == "sprint" || tab.key == kPrimaryTab || ((sort == "ai" || sort == "friend") && is_v1_name(of))) ||
                       !tab.detail.empty()) {
                return bad;
            }
        }
        const std::string& at = home.layout_selected;
        const std::string selected = at.compare(0, 7, "friend:") == 0 ? "ai:" + at.substr(7) : at;
        return selected.empty() || seen.count(selected) != 0 ? Status::Ok() : bad;
    }

    // v1's parseTabOrder: the header, then a name a line; blank lines and a last one without its newline are read.
    static Status order_of(const std::string& text, std::vector<std::string>& order) {
        constexpr std::string_view kHeader = "nexus tab order 1";
        if (text.compare(0, text.find('\n'), kHeader) != 0) return Status::Corrupt("tab-order.txt: invalid header");
        for (std::size_t at = kHeader.size() + 1; at < text.size();) {
            const std::size_t nl = std::min(text.find('\n', at), text.size());
            const std::string name = text.substr(at, nl - at);
            if (is_v1_name(name) && std::find(order.begin(), order.end(), name) == order.end()) order.push_back(name);
            at = nl + 1;
        }
        return Status::Ok();
    }

    Status read_tabs(V1Source& client, const std::map<std::string, std::uint64_t>& session_of) {
        V1ClientHomeState home;
        std::vector<std::string> order;
        std::string selected;
        bool layout = false, has_order = false, has_selected = false;
        if (const Status st = take(client, "tab-layout.json", layout,
                                   [&](const std::string& t) {
                                       const Status st = parse_v1_tab_layout_json(t, home);
                                       return st.ok() ? as_v1_reads(t, home) : st;
                                   });
            !st.ok()) {
            return st;
        }
        const auto ai_of = [](const std::string& key) {  // "friend:" is what v1 wrote before 1.0
            for (const std::string_view head : {std::string_view("ai:"), std::string_view("friend:")}) {
                if (key.compare(0, head.size(), head) == 0) return key.substr(head.size());
            }
            return std::string();
        };
        if (layout) {
            for (const V1LayoutTab& tab : home.layout_tabs) {
                primary_ = primary_ || tab.key == kPrimaryTab;
                const std::string ai = ai_of(tab.key);
                if (is_v1_name(ai) && std::find(order.begin(), order.end(), ai) == order.end()) order.push_back(ai);
            }
            has_order = !order.empty();
            selected = ai_of(home.layout_selected);
        } else {
            if (const Status st = take(client, "tab-order.txt", has_order,
                                       [&](const std::string& t) { return order_of(t, order); });
                !st.ok()) {
                return st;
            }
            if (const Status st = take(client, "selected-tab.txt", has_selected,
                                       [&](const std::string& t) { return parse_v1_selected_tab(t, selected); });
                !st.ok()) {
                return st;
            }
            std::string ai;
            for (const std::string_view head : {std::string_view("ai "), std::string_view("friend ")}) {
                if (selected.compare(0, head.size(), head) == 0) ai = selected.substr(head.size());
            }
            selected = ai;
        }
        if (has_order && !order.empty()) {
            std::string text = "nexus tab order 1\n";
            for (const std::string& ai : order) text += ai + "\n";
            add("tab-order.txt", text);
            notices_.push_back("the order of the tabs is carried as tab-order.txt, which v2's window does not read yet");
        }
        if (selected.empty()) return Status::Ok();
        const auto session = session_of.find(selected);
        if (session == session_of.end()) {
            notices_.push_back("the selected tab, " + selected + "'s, has no open conversation: v2's window chooses its own");
            return Status::Ok();
        }
        store::Writer w;
        w.u32(1);
        w.str(selected);
        w.u64(session->second);
        add("l6-roster-selection.bin", std::string(w.out().begin(), w.out().end()));
        return Status::Ok();
    }

    Status read_scale(V1Source& client) {
        std::string steps;
        bool good = false;
        const auto parse = [&](const std::string& t) {
            if (const Status st = parse_v1_text_scale(t, steps); !st.ok()) return st;
            const std::string digits = steps.substr(steps[0] == '-' ? 1 : 0);
            return !digits.empty() && digits.size() <= 6 && digits.find_first_not_of("0123456789") == std::string::npos
                       ? Status::Ok()
                       : Status::Corrupt("it gives no whole number of steps");
        };
        if (const Status st = take(client, "text-scale.txt", good, parse); !st.ok()) return st;
        if (!good) return Status::Ok();
        add("text-scale.txt", "nexus text scale 1\n" + steps + "\n");
        notices_.push_back("the text size is carried as text-scale.txt (" + steps + " steps of 0.1 from 1), which v2's window "
                           "does not read yet");
        return Status::Ok();
    }

    Status read_drafts(V1Source& client, const std::map<std::string, std::uint64_t>& session_of) {
        std::vector<V1ComposerEntry> composers;
        std::vector<V1KeptDraft> kept;
        V1ClientConfig config;
        bool good = false;
        if (const Status st = take(client, "config", good,
                                   [&](const std::string& t) { return parse_v1_client_config(t, config); });
            !st.ok()) {
            return st;
        }
        if (const Status st = take(client, "composers.txt", good,
                                   [&](const std::string& t) { return parse_v1_composers(t, composers); });
            !st.ok()) {
            return st;
        }
        if (!good) composers.clear();
        if (const Status st = take(client, "kept-drafts.txt", good,
                                   [&](const std::string& t) { return parse_v1_kept_drafts(t, kept); });
            !st.ok()) {
            return st;
        }
        if (!good) kept.clear();

        // The server this window is linked to: the one its config names (v1's default is localhost); when the files know only
        // one other, that one.
        std::set<std::string> servers;
        for (const auto& c : composers) servers.insert(c.server);
        for (const auto& k : kept) servers.insert(k.server);
        std::string server = config.server_host;
        if (servers.count(server) == 0 && servers.size() == 1) server = *servers.begin();

        std::map<std::string, std::vector<std::string>> parts;  // each AI's, the first typed first
        std::size_t elsewhere = 0, unreadable = 0;
        const auto part = [&](const std::string& at, const std::string& ai, const std::string& text) {
            if (text.empty()) return;
            if (at != server) {
                ++elsewhere;
            } else if (!is_valid_utf8(text)) {
                ++unreadable;
            } else if (auto& all = parts[ai]; std::find(all.begin(), all.end(), text) == all.end()) {
                all.push_back(text);
            }
        };
        for (const auto& c : composers) {
            part(c.server, c.ai, c.held);
            part(c.server, c.ai, c.draft);
        }
        for (const auto& k : kept) part(k.server, k.ai, k.draft);

        std::map<std::uint64_t, std::string> drafts;
        std::string homeless;
        for (const auto& [ai, texts] : parts) {
            const auto session = session_of.find(ai);
            if (ai == "@primary") {  // src/model.h kPrimaryChat
                primary_ = true;
                continue;
            }
            if (session == session_of.end()) {
                homeless += (homeless.empty() ? "" : ", ") + ai;
                continue;
            }
            std::string& all = drafts[session->second];
            for (const std::string& t : texts) all += (all.empty() ? "" : "\n\n") + t;
        }
        if (!homeless.empty()) {
            notices_.push_back("unsent text to an AI with no open conversation is not carried (" + homeless +
                               "): it is still in v1's composers.txt and kept-drafts.txt");
        }
        if (elsewhere != 0) {
            notices_.push_back(plural(elsewhere, "unsent text", "unsent texts") + " typed in a window linked to another server " +
                               "than " + server + " not carried");
        }
        if (unreadable != 0) notices_.push_back(plural(unreadable, "unsent text", "unsent texts") + " not UTF-8, not carried");
        if (drafts.empty()) return Status::Ok();

        store::Writer w;
        w.u32(kComposerFormat);
        w.u32(static_cast<std::uint32_t>(drafts.size()));
        for (const auto& [id, text] : drafts) {
            w.u64(id);
            w.str(text);
            w.u64(text.size());  // the caret
            w.u64(text.size());  // the selection's other end
            w.u32(0);            // quotes
            w.u32(0);            // images
        }
        w.u32(store::crc32c(store::ByteSpan(w.out())));
        if (w.out().size() > kComposerMaxBytes) {
            notices_.push_back("the unsent texts are over the 64 MiB v2's window reads: not carried");
            return Status::Ok();
        }
        add("l6-composers.bin", std::string(w.out().begin(), w.out().end()));
        count_ += drafts.size() - 1;
        return Status::Ok();
    }

    Status name_dropped(V1Source& client) {
        std::vector<V1DirEntry> entries;
        bool exists = false;
        if (const Status st = client.list_dir("", entries, exists); !st.ok()) return st;
        std::string names;
        for (const char* rel : {"terminals.txt", "hide-mode.txt", "quiet.txt", "session-quiet.txt"}) {
            if (std::any_of(entries.begin(), entries.end(), [&](const V1DirEntry& e) { return e.name == rel; })) {
                names += std::string(names.empty() ? "" : ", ") + rel;
            }
        }
        if (!names.empty()) {
            notices_.push_back("not carried, by decision, set again in v2 where wanted: the open terminals, hide mode and the "
                               "sound choices (" + names + ")");
        }
        return Status::Ok();
    }

    void add(const char* name, std::string bytes) {
        files_.emplace_back(name, std::move(bytes));
        ++count_;
    }

    std::vector<std::pair<std::string, std::string>> files_;
    std::vector<std::string> notices_;
    std::size_t count_ = 0;
    std::string dir_;       // v1's window directory
    bool primary_ = false;  // v1's window had something of the primary conversation
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_window_kind() { return std::make_unique<WindowKind>(); }

}  // namespace nexus::app::migration
