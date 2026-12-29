inline std::string bus_one_cell(std::string text) {
    for (char& c : text) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return text;
}

inline bool bus_same_ai(std::string_view a, std::string_view b) {
    return bus::ascii_lower(a) == bus::ascii_lower(b);
}

inline std::uint64_t bus_parse_u64(std::string_view text, bool& ok) {
    std::uint64_t n = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), n);
    ok = parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
    return n;
}

// v1 busAge (src/sync/hub.cpp).
inline std::string bus_age(std::uint64_t ms) {
    const std::uint64_t s = ms / 1000;
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m";
    return std::to_string(s / 3600) + "h " + std::to_string(s % 3600 / 60) + "m";
}

// v1 Hub's pending: what the driver holds and has not confirmed first, with how long it has held it, so that pending
// never says 0 while mail is held; then what waits here, one whose driver did not start among it.
inline std::string bus_pending_list(const bus::BusState& st, std::uint64_t session, std::uint64_t now,
                                    const std::vector<HeldByDriver>& in_driver = {}) {
    std::vector<const bus::BusMessage*> held, waiting;
    for (const auto& m : st.messages) {
        if (m.to_session != session) continue;
        const HeldByDriver* untaken = held_delivery(in_driver, m);
        if (m.stage == bus::MessageStage::TakenPending || (untaken != nullptr && !untaken->queued)) held.push_back(&m);
        if (untaken != nullptr && untaken->queued) waiting.push_back(&m);
        if (m.stage == bus::MessageStage::Queued || m.stage == bus::MessageStage::WakeFailed) waiting.push_back(&m);
    }
    const auto by_time = [](const bus::BusMessage* a, const bus::BusMessage* b) {
        return a->sent_at_ms != b->sent_at_ms ? a->sent_at_ms < b->sent_at_ms : a->seq < b->seq;
    };
    std::stable_sort(held.begin(), held.end(), by_time);
    std::stable_sort(waiting.begin(), waiting.end(), by_time);
    const std::size_t count = held.size() + waiting.size();
    std::string out = "Waiting " + std::to_string(count), items;
    std::uint64_t oldest = 0;
    std::size_t shown = 0;
    const auto show = [&](const bus::BusMessage& m, const std::string& where) {
        if (++shown <= 100) items += "\nNexus message from " + m.from_ai + "  " + bus_one_cell(m.subject) + where;
    };
    for (const auto* m : held) {
        const std::uint64_t given = m->stage == bus::MessageStage::Delivered ? m->delivered_at_ms : m->given_at_ms;
        const std::uint64_t age = now > given ? now - given : 0;
        oldest = std::max(oldest, age);
        show(*m, "  (held in the driver, " + bus_age(age) + ")");
    }
    for (const auto* m : waiting) show(*m, {});
    if (!held.empty()) out += " (" + std::to_string(held.size()) + " in driver, oldest " + bus_age(oldest) + ")";
    if (count > 100) items += "\nShowing the first 100.";
    return out + items;
}

inline std::string bus_kind_list() {
    std::string kinds;
    for (unsigned i = 0; i < static_cast<unsigned>(bus::NoteKind::Count); ++i) {
        if (i != 0) kinds += ", ";
        kinds += bus::kind_name(static_cast<bus::NoteKind>(i));
    }
    return kinds;
}

inline std::string bus_cut_status(std::string note, std::string& cut) {
    for (char& c : note) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    constexpr std::size_t kStatusBytes = 200;
    if (note.size() > kStatusBytes) {
        std::size_t end = kStatusBytes;
        while (end > 0 && (static_cast<unsigned char>(note[end]) & 0xC0) == 0x80) --end;
        cut = " It was " + std::to_string(note.size()) + " bytes, cut to its first " +
              std::to_string(end) + ": friends read one line of at most " +
              std::to_string(kStatusBytes) + " bytes.";
        note.resize(end);
    }
    return note;
}


inline std::string bus_trim_lower(std::string text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\n' || text.front() == '\r'))
        text.erase(text.begin());
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    return bus::ascii_lower(text);
}

inline std::string bus_roster_v1(std::string roster) {
    std::string text;
    std::size_t start = 0;
    while (start < roster.size()) {
        const std::size_t end = roster.find('\n', start);
        const std::string_view row = std::string_view(roster).substr(start, (end == std::string::npos ? roster.size() : end) - start);
        const std::size_t tab = row.find('\t');
        if (tab != std::string_view::npos) {
            const auto field = row.substr(tab + 1);
            const std::string on_duty = "on duty";
            if (field == on_duty || field.rfind(on_duty + "	", 0) == 0) {
                text.append(row.data(), tab + 1);
                text += "configured";
                text.append(field.data() + on_duty.size(), field.size() - on_duty.size());
            } else {
                text.append(row.data(), row.size());
            }
        } else {
            text.append(row.data(), row.size());
        }
        if (end == std::string::npos) break;
        text.push_back('\n');
        start = end + 1;
    }
    return text;
}

inline DutyAnswer BusDutyHost::peer_query(const CallerContext& caller, const PeerBusQuery& query) {
    if (!configured(caller.ai_name)) return {false, kDutyCallerRefusal};
    bus::BusState st;
    if (const auto loaded = bus_.snapshot_checked(st); !loaded.ok) return {false, loaded.message};
    const std::uint64_t session = session_of(caller.session_id);
    const bus::SessionEndpoint* mine = nullptr;
    for (const auto& sess : st.sessions) {
        if (!sess.archived && sess.id == session) mine = &sess;
    }
    const auto not_live = []() -> DutyAnswer {
        return {false, "This conversation is not a live session."};
    };
    if (query.action == "delivery") {
        for (const auto& m : st.messages) {
            if (m.id == query.id && bus_same_ai(m.from_ai, caller.ai_name)) return {true, v1_stage_line(st, m, held_by(m.to_session), clock_.now_ms())};
        }
        return {true, "No message with that id was sent from this conversation's AI."};
    }
    if (query.action == "who") {
        const std::string low = bus::ascii_lower(query.name);
        if (low == "live" || low == "offline") {
            return {true, "The native roster has no live/offline split."};
        }
        std::map<std::uint64_t, bus::BusEngine::TabSettings> settings;
        for (const auto& tab : st.sessions) {
            if (query.name.empty() || tab.archived || !tab_settings_) continue;
            if (const auto runs = tab_settings_(tab.id)) settings[tab.id] = {runs->first, runs->second};
        }
        const std::string roster = bus_.who(query.name, settings);
        if (roster.rfind("ERROR [", 0) == 0) return {false, roster};
        if (!query.name.empty()) {
            const std::string needle = std::string(1, '\n') + bus::ascii_lower(query.name) + "	";
            if (bus::ascii_lower(roster).find(needle) == std::string::npos) {
                return {true, "No AI named " + query.name + " is in this nexus or your message bus roster. nexus_bus_status who lists them."};
            }
        }
        return {true, bus_roster_v1(roster)};
    }
    if (query.action == "pending") {
        if (const auto refused = bus_session_gate(caller, st, session)) return *refused;
        if (mine == nullptr) return not_live();
        return {true, bus_pending_list(st, mine->id, clock_.now_ms(), held_by(mine->id))};
    }
    if (query.action == "show agents" || query.action == "show codex-agents") {
        if (const auto refused = bus_session_gate(caller, st, session)) return *refused;
        if (mine == nullptr) return not_live();
        const auto continuing = bus::continuing_session_id(st, mine->ai_uid);
        if (continuing && *continuing != 0 && *continuing != mine->id) {
            std::string line = "nexus delivers incoming peer messages to " + mine->ai_name +
                               "'s session " + std::to_string(*continuing) +
                               ", not to this one; a wake you set here for yourself comes back to this session. Send with nexus_bus_send, to another nexus AI. Set reply_to to the received message ID when replying.";
            return {true, line};
        }
        return {true, std::string("nexus delivers incoming peer messages to this conversation. Send with nexus_bus_send, to another nexus AI. Set reply_to to the received message ID when replying. In a turn another AI") + "'s message opens (peer talk), hide mode hides incoming bus messages and tool calls while showing any text you write to the person: answer that AI with nexus_bus_send, write text when the person should see what you are doing or asking, and you may end a routine peer turn with no text when nothing needs to be reported to the person."};
    }
    if (query.action == "show codex-wake") {
        if (const auto refused = bus_session_gate(caller, st, session)) return *refused;
        if (mine == nullptr) return not_live();
        const auto reported = bus_.driver_state(mine->id);
        if (!reported) {
            return {false, std::string("The session manager has not reported this session") + "'s driver, so show codex-wake cannot say whether a turn is open."};
        }
        std::string line = reported->turn_open ? "Active turn" : "Idle";
        line.push_back('\n');
        line += bus_pending_list(st, mine->id, clock_.now_ms(), held_by(mine->id));
        return {true, line};
    }
    if (query.action == "status") {
        auto said = bus_.said_status(caller.ai_name);
        if (query.has_taking) {
            if (query.taking == "clear") {
                said.taking.clear();
                if (!query.has_text) said.text.clear();
            } else {
                said.taking = query.taking;
            }
        }
        std::string cut;
        if (query.has_text) said.text = bus_cut_status(query.text, cut);
        bus_.set_said(caller.ai_name, said);
        std::string line = "Your status, as friends read it with who: " +
                          (said.text.empty() ? "nothing said" : said.text);
        if (!said.taking.empty()) line += "; " + said.taking + " for new work";
        line += ".";
        line += cut;
        return {true, line};
    }
    if (query.action == "notify") {
        std::uint32_t off = bus_.notify_off(caller.ai_name);
        if (query.has_on || query.has_off) {
            const std::string list = query.has_on ? query.on : query.off;
            std::uint32_t named = 0;
            std::size_t at = 0;
            while (at <= list.size()) {
                const auto comma = std::min(list.find(',', at), list.size());
                const std::string kind = list.substr(at, comma - at);
                const auto parsed = bus::kind_named(kind);
                if (!parsed) {
                    return {true, "No kind named \"" + kind + "\". The kinds: " + bus_kind_list() + "."};
                }
                named |= bus::bit(*parsed);
                if (comma == list.size()) break;
                at = comma + 1;
            }
            if (query.has_on) off &= ~named;
            else off |= named;
            bus_.set_notify_off(caller.ai_name, off);
        }
        std::string on_list, off_list;
        for (unsigned i = 0; i < static_cast<unsigned>(bus::NoteKind::Count); ++i) {
            auto& dest = (off & bus::bit(static_cast<bus::NoteKind>(i))) ? off_list : on_list;
            if (!dest.empty()) dest += ", ";
            dest += bus::kind_name(static_cast<bus::NoteKind>(i));
        }
        if (on_list.empty()) on_list = "none";
        if (off_list.empty()) off_list = "none";
        std::string line = "Friend notes you get: " + on_list + ".";
        line.push_back('\n');
        line += "Off: " + off_list + ".";
        line += " This server sends no friend note yet, and forgets this choice when it restarts.";
        return {true, line};
    }
    return {false, "Unknown bus action."};
}


inline std::string bus_short_name(std::string_view text) {
    constexpr std::size_t kSessionLabelChars = 48;
    while (!text.empty()) {
        const auto nl = text.find("\n");
        std::string_view line = text.substr(0, nl == std::string_view::npos ? text.size() : nl);
        const auto from = line.find_first_not_of(" \t\r");
        if (from != std::string_view::npos) {
            const auto last = line.find_last_not_of(" \t\r");
            line = line.substr(from, last - from + 1);
            std::size_t at = 0, chars = 0;
            while (at < line.size() && chars < kSessionLabelChars) {
                ++at;
                while (at < line.size() && (static_cast<unsigned char>(line[at]) & 0xC0) == 0x80) ++at;
                ++chars;
            }
            if (at < line.size()) return std::string(line.substr(0, at)) + "\u2026";
            return std::string(line);
        }
        if (nl == std::string_view::npos) break;
        text.remove_prefix(nl + 1);
    }
    return {};
}

inline bool bus_ai_known(const bus::BusState& st, std::string_view name) {
    const std::string want = bus::ascii_lower(name);
    for (const auto& ai : st.ais) {
        if (!ai.removed && bus::ascii_lower(ai.name) == want) return true;
    }
    return false;
}

inline bool bus_has_live_session(const bus::BusState& st, std::string_view name) {
    const std::string want = bus::ascii_lower(name);
    for (const auto& session : st.sessions) {
        if (!session.archived && bus::ascii_lower(session.ai_name) == want) return true;
    }
    return false;
}

inline std::string bus_cell(std::string text) {
    for (char& c : text) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return text;
}

inline std::string bus_shown_setting(const std::string& value) {
    return value.empty() ? std::string("default") : bus_cell(value);
}

// name, show sessions, start and restart. An empty start or restart callback says who else can do it.
class BusSessionTools final : public SessionToolsHost {
public:
    using ModelFn = std::function<std::optional<std::pair<std::string, std::string>>(std::uint64_t)>;
    using AnswerFn = std::function<DutyAnswer(const CallerContext&, const std::string&)>;

    // The sessions' names as the window's menu has them: `keep` takes the one an AI gives, and gives why it was not kept;
    // `shown` is a session's own name, else the first words of its first prompt, else nothing.
    struct Names {
        std::function<std::string(std::uint64_t session, const std::string& name)> keep;
        std::function<std::string(std::uint64_t session)> shown;
    };

    BusSessionTools(bus::BusEngine& bus, ModelFn model, Names names, AnswerFn start, AnswerFn restart)
        : bus_(bus), model_(std::move(model)), names_(std::move(names)), start_(std::move(start)), restart_(std::move(restart)) {}

    DutyAnswer name_session(const CallerContext& caller, const std::string& text) override {
        const std::string name = bus::ascii_lower(bus_short_name(text));
        if (name.empty() || name == "clear") return {true, "Give the name as some words."};
        bool parsed = false;
        const std::uint64_t session = bus_parse_u64(caller.session_id, parsed);
        if (caller.session_id == "0") return {false, kSeatUnbound};
        if (!parsed || session == 0) return {false, "This conversation is not a live session."};
        bus::BusState st;
        if (const auto loaded = bus_.snapshot_checked(st); !loaded.ok) return {false, loaded.message};
        if (const auto refused = bus_session_gate(caller, st, session)) return *refused;
        // v1 src/sync/hub.cpp:943-955.
        const std::string failed = names_.keep ? names_.keep(session, name) : std::string("this server keeps no names");
        if (!failed.empty()) return {true, "The name was not kept: " + failed};
        return {true, "This session is named \"" + name + "\": its AI's session menu shows it."};
    }

    DutyAnswer show_sessions(const CallerContext&, const std::string& name, const std::string& after) override {
        bool parsed = false;
        const std::uint64_t cursor = bus_parse_u64(after.empty() ? std::string("0") : after, parsed);
        if (!parsed) return {false, "Invalid session ID."};
        bus::BusState st;
        if (const auto loaded = bus_.snapshot_checked(st); !loaded.ok) return {false, loaded.message};
        if (!name.empty() && !bus_ai_known(st, name)) return {true, "No such Nexus AI."};
        const std::string want = bus::ascii_lower(name);
        std::vector<const bus::SessionEndpoint*> rows;
        for (const auto& session : st.sessions) {
            if (session.archived || session.id <= cursor) continue;
            if (!want.empty() && bus::ascii_lower(session.ai_name) != want) continue;
            rows.push_back(&session);
        }
        std::stable_sort(rows.begin(), rows.end(), [](const bus::SessionEndpoint* a, const bus::SessionEndpoint* b) {
            return a->id < b->id;
        });
        std::string out = std::string("ID") + "\t" + "AI" + "\t" + "Tab name" + "\t" + "Address" + "\t" + "Model" + "\t" + "Effort";
        std::uint64_t last = cursor;
        unsigned count = 0;
        for (const auto* session : rows) {
            if (++count > 32) {
                return {true, out + "\nMore sessions: repeat with after=" + std::to_string(last)};
            }
            std::string title = names_.shown ? names_.shown(session->id) : std::string();
            if (title.empty()) title = "new session";
            title = bus_cell(std::move(title));
            std::string model = "not recorded";
            std::string effort = "not recorded";
            if (model_) {
                if (const auto reported = model_(session->id)) {
                    model = bus_shown_setting(reported->first);
                    effort = bus_shown_setting(reported->second);
                }
            }
            out += "\n" + std::to_string(session->id) + "\t" + session->ai_name + "\t" + title +
                   "\tnexus-" + session->ai_name + "-" + std::to_string(session->id) + "\t" + model +
                   "\t" + effort;
            last = session->id;
        }
        return {true, out};
    }

    DutyAnswer start_ai(const CallerContext& caller, const std::string& name) override {
        if (!start_) return {false, kSessionStartMissing};
        bus::BusState st;
        if (const auto loaded = bus_.snapshot_checked(st); !loaded.ok) return {false, loaded.message};
        if (!bus_ai_known(st, name)) {
            return {false, "No AI named " + name + " is in this nexus. nexus_bus_status who lists them."};
        }
        if (!bus_has_live_session(st, name)) {
            return {false, name + " has no session on this server: nothing to start. Its first prompt or message starts one."};
        }
        return start_(caller, name);
    }

    DutyAnswer restart_ai(const CallerContext& caller, const std::string& name) override {
        if (!restart_) return {false, kSessionRestartMissing};
        bus::BusState st;
        if (const auto loaded = bus_.snapshot_checked(st); !loaded.ok) return {false, loaded.message};
        if (!bus_ai_known(st, name)) {
            return {false, "No AI named " + name + " is in this nexus. nexus_bus_status who lists them."};
        }
        if (!bus_has_live_session(st, name)) {
            return {false, name + " has no session on this server: nothing to restart. Its first prompt or message starts one."};
        }
        return restart_(caller, name);
    }

private:
    bus::BusEngine& bus_;
    ModelFn model_;
    Names names_;
    AnswerFn start_;
    AnswerFn restart_;
};

