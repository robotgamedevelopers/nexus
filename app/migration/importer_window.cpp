// The window kind (row 5.3; docs/design/import-decisions.md, kinds 13 and 14): what the person had typed and not sent, the
// order of his tabs, the tab he was in and the size of his text, from v1's window directory (V1Source::client()) into the
// files the v2 window reads at the top of its state directory (engine.cpp run_window).
//
// Where v1 keeps them (v1.0.80 src/tab_order.h): tab-layout.json (every tab in order and the selected one) and, for a
// window that never wrote it, tab-order.txt and selected-tab.txt; text-scale.txt; session-quiet.txt and quiet.txt; composers.txt (each AI tab's held message
// and draft) and kept-drafts.txt (the drafts of AIs without a tab), both by the server the window is linked to and the AI.
//
// What maps to what:
//   l6-composers.bin         for each AI's continuing session, which is the one its tab shows, the held message as held and the
//     (composer_checkpoint.h  draft as draft, the caret at its end. The kept draft is joined to the draft as v1 does it (src/
//      ComposerCheckpoint)    tab_order.cpp ComposerKeeper): the saved one first, a blank line between, but for one that is in the
//                             kept one already. Nothing is ever sent by it. What was typed in a window linked to another machine's
//                             server is of that server's AIs, whatever their names: it stays in v1's files, and a notice says so.
//   l6-roster-selection.bin  the selected AI and its continuing session. Any other tab selected (the sprint tab, a
//     (roster_selection.h)    terminal): no file, and v2 opens where it does by itself.
//   tab-order.txt            the AIs in their order, in v1's own form (app/engine/tab_order.h).
//   text-scale.txt           the steps, in v1's own form (app/engine/text_scale.h). The window does not open that yet
//                             (#2424): a notice.
//   session-quiet.txt        which conversations are quiet, /quiet and /loud, each under the key v2's window asks by: v2's
//     (window_sounds.h)       server id, the session's id, its AI and the account it has in v2. v1 keys them by the server's
//                             name and the account the conversation had: a row of another server, or of an account the
//                             conversation no longer has, is not carried (counted in a notice). quiet.txt is carried as it is.
//   not carried            v1's primary conversation (the installing AI's, no AI of the roster): its place, its selection and
//                             its unsent text are a notice.
//   dropped, by decision     terminals, hide mode: named in one notice when there are any.
// A window that is still open goes on writing these files with v1's server stopped: the receipt names the directory they were
// read in, and the gate says which have changed since (importer_gate.cpp). v1 leaves a file it cannot read
// as it is and starts without it; so does the import, with a notice. No text the person
// typed is in a notice.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"
#include "v1_json.h"

#include "../drivers/sessions.h"
#include "../store/codec.h"

#include "v1_parsers.h"

#include <algorithm>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "window";
constexpr std::string_view kPrimaryTab = "primary";  // src/tab_order.cpp keyOf
// composer_checkpoint.h: "NCP1", and the most its reader takes.
constexpr std::uint32_t kComposerFormat = 0x3150434Eu;
constexpr std::uint32_t kComposerFormatWithHeld = 0x3350434Eu;  // "NCP3": each draft's held text too
constexpr std::size_t kComposerMaxBytes = 64u * 1024u * 1024u;

std::string plural(std::size_t n, const std::string& one, const std::string& many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

// v1 reads the header and the one line after it, and nothing further (src/tab_order.cpp parseSelectedTab, parseTextScale).
std::string two_lines(const std::string& text) {
    const auto first = text.find('\n');
    return first == std::string::npos ? text : text.substr(0, text.find('\n', first + 1));
}

// Whether a server a window's config names is the one of this machine, whose directory is imported.
bool of_this_machine(std::string name) {
    const auto lower = [](std::string& s) {
        for (char& c : s) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    };
    lower(name);
    if (name == "localhost" || name == "127.0.0.1" || name == "::1") return true;
#if defined(_WIN32)
    return false;
#else
    char buffer[256] = {};
    if (::gethostname(buffer, sizeof(buffer) - 1) != 0) return false;
    std::string mine = buffer;
    lower(mine);
    const std::string brief = mine.substr(0, mine.find('.'));
    return !brief.empty() && (name == mine || name == brief || name == brief + ".local");
#endif
}

class WindowKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        notices_.clear();
        primary_ = false;
        order_.clear();
        selected_.clear();
        scale_.clear();
        parts_.clear();
        quiet_.clear();
        quiet_by_default_ = false;
        sessions_ = {};
        goals_.clear();
        V1Source* client = v1.client();
        if (client == nullptr) {
            notices_.push_back("v1's window directory was not given (--client), so unsent text, the order of the tabs, the "
                               "selected tab, the text size and the /quiet choices are not carried");
            return Status::Ok();
        }
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        for (const auto& [id, s] : store.sessions) sessions_[id] = {s.info.ai_name, s.info.account};
        if (const Status st = read_tabs(*client); !st.ok()) return st;
        if (const Status st = read_scale(*client); !st.ok()) return st;
        if (const Status st = read_typed(*client); !st.ok()) return st;
        if (primary_) {
            notices_.push_back("v1's primary conversation, the installing AI's own, is no AI of the roster and has no tab in v2's "
                               "window: its place among the tabs, its selection and its unsent text, where it had them, are "
                               "not carried, and are still in v1's files");
        }
        for (auto& [id, goal] : v1.goals_unset()) {
            const auto typed = goal.tab_of.empty() ? parts_.end() : parts_.find(goal.tab_of);
            goal.in_prompt = typed == parts_.end() || (typed->second.held.empty() && typed->second.draft.empty());
            if (goal.in_prompt) goals_[id] = goal.goal;
        }
        return name_dropped(*client);
    }

    Status write(V1Source&, ImportSink& v2) override {
        files_.clear();
        late_.clear();
        count_ = 0;
        // The conversation an AI's tab shows is the one the bus continues it in, as the sessions kind chose it.
        std::map<std::string, std::uint64_t> session_of;
        V2Bus bus;
        if (!sessions_.empty()) {
            if (const Status st = open_v2_bus(v2, kKind, {}, bus, late_); !st.ok()) return st;
            for (const auto& ai : bus.meta.ais) {
                const auto it = bus.meta.continuing_sessions.find(ai.ai_uid);
                if (it != bus.meta.continuing_sessions.end()) session_of.emplace(ai.name, it->second);
            }
        }
        if (!order_.empty()) {
            std::string text = "nexus tab order 1\n";
            for (const std::string& ai : order_) text += ai + "\n";
            add("tab-order.txt", text);
        }
        if (!selected_.empty()) select(session_of);
        if (!scale_.empty()) add("text-scale.txt", "nexus text scale 1\n" + scale_ + "\n");
        write_drafts(session_of);
        if (const Status st = write_quiet(bus); !st.ok()) return st;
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
    std::vector<std::string> notices() const override {
        std::vector<std::string> all = notices_;
        all.insert(all.end(), late_.begin(), late_.end());
        return all;
    }

private:
    // A file of v1's window: Ok with `text` when it is there and `parse` takes it; a notice when it is there and does not.
    template <typename Parse>
    Status take(V1Source& client, const char* rel, bool& good, Parse parse) {
        good = false;
        std::string text;
        bool exists = false;
        if (const Status st = client.read_file(rel, text, exists); !st.ok()) {
            if (st.code != StatusCode::Refused) return st;
            notices_.push_back(kCameWithout + std::string("v1's ") + rel + " is not carried: " + st.message);
            return Status::Ok();
        }
        if (!exists) return Status::Ok();
        if (const Status st = parse(text); !st.ok()) {
            notices_.push_back(kCameWithout + std::string("v1's ") + rel + " does not read, so it is not carried: " + st.message);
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

    Status read_tabs(V1Source& client) {
        V1ClientHomeState home;
        std::vector<std::string>& order = order_;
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
            has_order = true;
            selected = ai_of(home.layout_selected);
        } else {
            if (const Status st = take(client, "tab-order.txt", has_order,
                                       [&](const std::string& t) { return order_of(t, order); });
                !st.ok()) {
                return st;
            }
            if (const Status st = take(client, "selected-tab.txt", has_selected,
                                       [&](const std::string& t) { return parse_v1_selected_tab(two_lines(t), selected); });
                !st.ok()) {
                return st;
            }
            std::string ai;
            for (const std::string_view head : {std::string_view("ai "), std::string_view("friend ")}) {
                if (selected.compare(0, head.size(), head) == 0) ai = selected.substr(head.size());
            }
            selected = ai;
        }
        if (!has_order) order.clear();
        selected_ = selected;
        return Status::Ok();
    }

    void select(const std::map<std::string, std::uint64_t>& session_of) {
        const auto session = session_of.find(selected_);
        if (session == session_of.end()) {
            late_.push_back("the selected tab, " + selected_ + "'s, has no open conversation: v2's window chooses its own");
            return;
        }
        store::Writer w;
        w.u32(1);
        w.str(selected_);
        w.u64(session->second);
        add("l6-roster-selection.bin", std::string(w.out().begin(), w.out().end()));
    }

    Status read_scale(V1Source& client) {
        std::string steps;
        bool good = false;
        const auto parse = [&](const std::string& t) {
            if (const Status st = parse_v1_text_scale(two_lines(t), steps); !st.ok()) return st;
            const std::string digits = steps.substr(steps[0] == '-' ? 1 : 0);
            return !digits.empty() && digits.size() <= 6 && digits.find_first_not_of("0123456789") == std::string::npos
                       ? Status::Ok()
                       : Status::Corrupt("it gives no whole number of steps");
        };
        if (const Status st = take(client, "text-scale.txt", good, parse); !st.ok()) return st;
        if (!good) return Status::Ok();
        scale_ = steps;
        notices_.push_back("the text size is carried as text-scale.txt (" + steps + " steps of 0.1 from 1), which v2's window "
                           "does not read before #2424");
        return Status::Ok();
    }

    // What was typed and not sent, and which conversations are quiet: both by the server the window is linked to.
    Status read_typed(V1Source& client) {
        std::vector<V1ComposerEntry> composers;
        std::vector<V1KeptDraft> kept;
        V1ClientConfig config;
        bool good = false;
        const std::size_t said = notices_.size();
        if (const Status st = take(client, "config", good,
                                   [&](const std::string& t) { return parse_v1_client_config(t, config); });
            !st.ok()) {
            return st;
        }
        if (notices_.size() != said) config = V1ClientConfig{};  // it does not read, as far as it came
        // Whether v1's window had its server from elsewhere: a config that names one, or that does not read, says not so.
        const bool unnamed = !config.server_set && notices_.size() == said;
        const std::string linked = config.server_host;
        const bool here = !config.server_set || of_this_machine(linked);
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
        bool whole_file = true;
        std::map<std::string, bool> rows;  // v1's keys: "<server> <session> <AI> <account>" (src/frame_host.cpp soundScope)
        if (const Status st = take(client, "session-quiet.txt", good, [&](const std::string& t) {
                whole_file = quiet_rows(t, rows);
                return Status::Ok();
            });
            !st.ok()) {
            return st;
        }
        if (!whole_file) notices_.push_back("v1's session-quiet.txt has a row that does not read: it and those after it are not carried, as v1 has it");
        if (const Status st = take(client, "quiet.txt", good, [&](const std::string& t) {
                quiet_by_default_ = t == "on\n";  // anything else is "no" to v1
                return Status::Ok();
            });
            !st.ok()) {
            return st;
        }

        // The server this window is linked to: the one its config names (v1's default is localhost). When it names none and
        // the files know only one other, that one, and it is said: another server's text never goes into a prompt here
        // unsaid, though an AI has the same name in both.
        std::set<std::string> servers;
        for (const auto& c : composers) servers.insert(c.server);
        for (const auto& k : kept) servers.insert(k.server);
        for (const auto& [key, quiet] : rows) servers.insert(key.substr(0, key.find(' ')));
        std::string server = here ? linked : "localhost";
        if (unnamed && servers.count(server) == 0 && servers.size() == 1) {
            server = *servers.begin();
            notices_.push_back("v1's window config names no server: its unsent texts and its /quiet choices are taken for this "
                               "server's, the only one they name (" + server + ")");
        }

        std::size_t elsewhere = 0, unreadable = 0;
        std::size_t there = 0;  // of the server the window is linked to, on another machine
        const auto ours = [&](const std::string& at, const std::string& text) {
            if (text.empty()) return false;
            if (at != server) {
                ++elsewhere;
                there += !here && at == linked;
                return false;
            }
            if (is_valid_utf8(text)) return true;
            ++unreadable;
            return false;
        };
        for (const auto& c : composers) {
            if (ours(c.server, c.held)) parts_[c.ai].held = c.held;
            if (ours(c.server, c.draft)) parts_[c.ai].draft = c.draft;
        }
        for (const auto& k : kept) {
            if (!ours(k.server, k.draft)) continue;
            std::string& draft = parts_[k.ai].draft;
            if (draft.empty() || k.draft.find(draft) != std::string::npos) draft = k.draft;
            else draft += "\n\n" + k.draft;
        }
        if (parts_.erase("@primary") != 0) primary_ = true;  // src/model.h kPrimaryChat
        if (elsewhere != 0) {
            notices_.push_back(plural(elsewhere, "unsent text", "unsent texts") + " typed in a window linked to another server " +
                               "than " + server + " not carried");
        }
        if (there != 0) {
            notices_.push_back("v1's window is linked to " + linked + ", which is not this machine: " + plural(there, "unsent text", "unsent texts") +
                               " to its AIs stay in v1's composers.txt and kept-drafts.txt, and in no conversation here");
        }
        if (unreadable != 0) notices_.push_back(plural(unreadable, "unsent text", "unsent texts") + " not UTF-8, not carried");

        std::size_t passed = 0;
        for (const auto& [key, quiet] : rows) {
            std::istringstream words(key);
            std::string at, ai, account, more;
            std::uint64_t id = 0;
            const bool whole = static_cast<bool>(words >> at >> id >> ai >> account) && !(words >> more);
            const auto s = sessions_.find(id);
            if (whole && at == server && s != sessions_.end() && s->second.first == ai && s->second.second == account) {
                quiet_[id] = quiet;
            } else {
                ++passed;
            }
        }
        if (passed != 0) {
            notices_.push_back(plural(passed, "/quiet or /loud choice", "/quiet or /loud choices") + " not carried: of another " +
                               "server than " + server + ", or of a conversation or an account v1 no longer has there");
        }
        return Status::Ok();
    }

    // v1's own read of session-quiet.txt (src/sound_choices.cpp): up to the first row that is not one; whether it was all.
    static bool quiet_rows(const std::string& text, std::map<std::string, bool>& rows) {
        std::istringstream in(text);
        std::string key;
        bool quiet = false;
        while (in >> std::quoted(key) >> quiet) rows[key] = quiet;
        return in.eof();
    }

    Status write_quiet(V2Bus& bus) {
        if (quiet_by_default_) add("quiet.txt", "on\n");
        std::map<std::string, bool> rows;
        for (const auto& [id, quiet] : quiet_) {
            store::Record rec;
            drivers::SessionSnapshot snap;
            if (!bus.store->get_into(drivers::DriverSessionManager::kSessionKind, std::to_string(id), rec) ||
                !drivers::decode_session_record(store::ByteSpan(rec.value), snap).is_ok()) {
                return Status::IoError("import: window: session " + std::to_string(id) + " does not read back");
            }
            rows[bus.meta.server_guid + " " + std::to_string(id) + " " + sessions_[id].first + " " + snap.config.account] = quiet;
        }
        if (rows.empty()) return Status::Ok();
        std::ostringstream out;
        for (const auto& [key, quiet] : rows) out << std::quoted(key) << ' ' << quiet << '\n';
        add("session-quiet.txt", out.str());
        count_ += rows.size() - 1;
        return Status::Ok();
    }

    void write_drafts(const std::map<std::string, std::uint64_t>& session_of) {
        std::map<std::uint64_t, Unsent> drafts;
        std::string homeless;
        for (const auto& [ai, texts] : parts_) {
            const auto session = session_of.find(ai);
            if (session == session_of.end()) {
                homeless += (homeless.empty() ? "" : ", ") + ai;
                continue;
            }
            drafts[session->second] = texts;
        }
        if (!homeless.empty()) {
            late_.push_back("unsent text to an AI with no open conversation is not carried (" + homeless +
                               "): it is still in v1's composers.txt and kept-drafts.txt");
        }
        for (const auto& [id, goal] : goals_) drafts[id].draft = "/goal " + goal;  // where nothing was typed; only the person's Enter sets it
        if (drafts.empty()) return;

        const bool held = std::any_of(drafts.begin(), drafts.end(), [](const auto& d) { return !d.second.held.empty(); });
        store::Writer w;
        w.u32(held ? kComposerFormatWithHeld : kComposerFormat);
        w.u32(static_cast<std::uint32_t>(drafts.size()));
        for (const auto& [id, unsent] : drafts) {
            w.u64(id);
            w.str(unsent.draft);
            if (held) {
                w.str(unsent.held);
                w.u32(0);  // of what is held, messages that came back
            }
            w.u64(unsent.draft.size());  // the caret
            w.u64(unsent.draft.size());  // the selection's other end
            w.u32(0);            // quotes
            w.u32(0);            // images
        }
        if (held) w.bytes({});  // commands on their way: none
        w.u32(store::crc32c(store::ByteSpan(w.out())));
        if (w.out().size() > kComposerMaxBytes) {
            late_.push_back("the unsent texts are over the 64 MiB v2's window reads: not carried");
            return;
        }
        add("l6-composers.bin", std::string(w.out().begin(), w.out().end()));
        count_ += drafts.size() - 1;
    }

    Status name_dropped(V1Source& client) {
        std::vector<V1DirEntry> entries;
        bool exists = false;
        if (const Status st = client.list_dir("", entries, exists); !st.ok()) return st;
        std::string names;
        for (const char* rel : {"terminals.txt", "hide-mode.txt"}) {
            if (std::any_of(entries.begin(), entries.end(), [&](const V1DirEntry& e) { return e.name == rel; })) {
                names += std::string(names.empty() ? "" : ", ") + rel;
            }
        }
        if (!names.empty()) {
            notices_.push_back("not carried, by decision, set again in v2 where wanted: the open terminals and hide mode "
                               "(" + names + ")");
        }
        return Status::Ok();
    }

    void add(const char* name, std::string bytes) {
        files_.emplace_back(name, std::move(bytes));
        ++count_;
    }

    std::vector<std::pair<std::string, std::string>> files_;
    std::vector<std::string> notices_, late_;  // of the reading, of the writing
    std::size_t count_ = 0;
    std::vector<std::string> order_;                           // the AIs, as their tabs stand
    std::string selected_, scale_;                             // the selected AI; the steps
    // What was typed to an AI and not sent.
    struct Unsent {
        std::string held, draft;
    };
    std::map<std::string, Unsent> parts_;
    std::map<std::uint64_t, std::string> goals_;  // V1Source::goals_unset
    std::map<std::uint64_t, bool> quiet_;
    bool quiet_by_default_ = false;
    std::map<std::uint64_t, std::pair<std::string, std::string>> sessions_;  // v1's: the AI and the account
    bool primary_ = false;  // v1's window had something of the primary conversation
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_window_kind() { return std::make_unique<WindowKind>(); }

}  // namespace nexus::app::migration
