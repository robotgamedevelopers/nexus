// nexus application, layer A7: nexus_asked and its round store (asked.h; ported from v1 src/server/house.cpp).
#include "app/broker/asked.h"

#include <algorithm>
#include <cctype>
#include <iterator>

namespace nexus::app::broker::asked {
namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

std::string trim(std::string_view s) {
    std::size_t b = 0, e = s.size();
    while (b < e && is_space(s[b])) ++b;
    while (e > b && is_space(s[e - 1])) --e;
    return std::string(s.substr(b, e - b));
}

// At most `n` bytes of `s` on one line, cut at a whole character, "..." when cut.
std::string cut(std::string_view s, std::size_t n) {
    std::string one;
    for (char c : s) one += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    if (one.size() <= n) return one;
    std::size_t end = n;
    while (end > 0 && (static_cast<unsigned char>(one[end]) & 0xC0) == 0x80) --end;
    return one.substr(0, end) + "...";
}

std::uint64_t number(const std::map<std::string, std::string>& r, const char* key) {
    const auto it = r.find(key);
    if (it == r.end() || it->second.empty() || it->second.size() > 19 ||
        it->second.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    return std::stoull(it->second);
}

std::string get(const std::map<std::string, std::string>& r, const char* key) {
    const auto it = r.find(key);
    return it == r.end() ? std::string() : it->second;
}

std::map<std::string, std::string> as_map(const Fields& fields) {
    std::map<std::string, std::string> out;
    for (const auto& kv : fields) out[kv.first] = kv.second;
    return out;
}

std::string short_build(const std::string& build) { return build.substr(0, 8); }

// "nexus 0.2.17, build 3f2a1b9c", or what is known of it.
std::string named(const std::string& version, const std::string& build) {
    if (build.empty()) return "a build run from a build tree";
    return (version.empty() ? std::string("nexus") : "nexus " + version) + ", build " + short_build(build);
}

bool whole_text(const std::string& s) { return s.find('\0') == std::string::npos; }

// A double-quoted string of a roadmap row starting at s[i] == '"': its text, with i past its closing quote.
std::string quoted(std::string_view s, std::size_t& i) {
    std::string out;
    for (++i; i < s.size() && s[i] != '"'; ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) ++i;
        out += s[i];
    }
    if (i < s.size()) ++i;
    return out;
}

// Days since 1970-01-01 to a civil date (Howard Hinnant's days_from_civil inverse).
void civil(std::int64_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<int>(static_cast<std::int64_t>(yoe) + era * 400 + (m <= 2 ? 1 : 0));
}

std::string two(unsigned v) { return std::string(1, static_cast<char>('0' + v / 10)) + static_cast<char>('0' + v % 10); }

std::string json_shown(const JsonValue& v) {
    if (v.is_string()) return v.string_val;
    return dump_json(v);
}

BrokerInfraResult result(const CallerContext& caller, bool ok, std::string text, const std::string& action,
                         const std::string& target) {
    BrokerInfraResult r;
    r.ok = ok;
    r.refused = false;
    r.text = std::move(text);
    r.capability = "asked." + action;
    r.target = target;
    r.action = action;
    r.domain = caller.access_domain();
    return r;
}

// The v1 drivers' check, ^[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$: any run of digits after the day, no length cap
// (a round the store could not hold is then "not the open round", as v1's server says).
bool round_shaped(const std::string& r) {
    if (r.size() < 10) return false;
    for (std::size_t i = 0; i < 10; ++i)
        if ((i == 4 || i == 7) ? r[i] != '-' : (r[i] < '0' || r[i] > '9')) return false;
    if (r.size() == 10) return true;
    if (r[10] != '-' || r.size() == 11) return false;
    return r.find_first_not_of("0123456789", 11) == std::string::npos;
}

}  // namespace

// ---- records ----

std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        default: out += c;
        }
    }
    return out;
}

std::string unescape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\' || i + 1 == text.size()) {
            out += text[i];
            continue;
        }
        const char n = text[++i];
        out += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
    }
    return out;
}

std::string record_line(const Fields& fields) {
    std::string line;
    for (const auto& kv : fields) {
        if (!line.empty()) line += '\t';
        line += kv.first + "=" + escape(kv.second);
    }
    return line + "\n";
}

std::map<std::string, std::string> parse_record(std::string_view line) {
    std::map<std::string, std::string> out;
    std::size_t start = 0;
    while (start <= line.size()) {
        const std::size_t tab = line.find('\t', start);
        const std::string_view field =
            line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start);
        const std::size_t eq = field.find('=');
        if (eq != std::string_view::npos && eq > 0) out[std::string(field.substr(0, eq))] = unescape(field.substr(eq + 1));
        if (tab == std::string_view::npos) break;
        start = tab + 1;
    }
    return out;
}

bool MemoryAskedStore::load(std::vector<Record>& out, std::string& why) {
    if (fail_load) {
        why = "cannot read the asked records: injected failure";
        return false;
    }
    out = records;
    return true;
}

bool MemoryAskedStore::append(const std::vector<Record>& batch, std::string& why) {
    if (fail_next > 0) {
        --fail_next;
        why = "cannot write asked/" + (batch.empty() ? std::string() : batch.front().stream) + ": No space left on device";
        return false;
    }
    records.insert(records.end(), batch.begin(), batch.end());
    return true;
}

Rows parse_friends_asked_rows(std::string_view roadmap) {
    Rows rows;
    for (std::size_t at = roadmap.find("(:id \"t-fa-"); at != std::string_view::npos;
         at = roadmap.find("(:id \"t-fa-", at + 1)) {
        std::size_t i = at + 5;
        const std::string id = quoted(roadmap, i);
        const std::size_t end = roadmap.find("(:id ", i);
        const std::string_view row = roadmap.substr(i, end == std::string_view::npos ? std::string_view::npos : end - i);
        Row r;
        if (const std::size_t t = row.find(":title \""); t != std::string_view::npos) {
            std::size_t j = t + 7;
            r.title = quoted(row, j);
        }
        if (const std::size_t st = row.find(":state :"); st != std::string_view::npos) {
            std::size_t j = st + 8;
            while (j < row.size() && (std::isalnum(static_cast<unsigned char>(row[j])) || row[j] == '-')) r.state += row[j++];
        }
        rows[id] = r;
    }
    return rows;
}

bool valid_round(std::string_view r) {
    if (r.size() < 10 || r.size() > 16) return false;
    for (std::size_t i = 0; i < r.size(); ++i) {
        const char c = r[i];
        if (i == 4 || i == 7 || i == 10) {
            if (c != '-') return false;
        } else if (c < '0' || c > '9') {
            return false;
        }
    }
    return r.size() != 11;
}

std::string utc_minute(std::uint64_t ms) {
    const std::uint64_t secs = ms / 1000;
    const std::int64_t days = static_cast<std::int64_t>(secs / 86400);
    const unsigned in_day = static_cast<unsigned>(secs % 86400);
    int y = 0;
    unsigned m = 0, d = 0;
    civil(days, y, m, d);
    return std::to_string(y) + "-" + two(m) + "-" + two(d) + " " + two(in_day / 3600) + ":" + two(in_day / 60 % 60) +
           " UTC";
}

std::string utc_day(std::uint64_t ms) { return utc_minute(ms).substr(0, 10); }

// ---- the rounds ----

AskedRounds::AskedRounds(AskedStore& store, Running running, Hooks hooks)
    : store_(store), running_(std::move(running)), hooks_(std::move(hooks)) {}

bool AskedRounds::write(const std::string& stream, const Fields& fields, std::string* why) {
    return write_all({Record{stream, fields}}, why);
}

bool AskedRounds::write_all(const std::vector<Record>& batch, std::string* why) {
    std::string problem;
    if (store_.append(batch, problem)) return true;
    trouble_ = problem;
    if (why) *why = problem;
    return false;
}

bool AskedRounds::load(std::string* why) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<Record> records;
    std::string problem;
    if (!store_.load(records, problem)) {
        trouble_ = problem;
        if (why) *why = problem;
        return false;
    }
    rounds_.clear();
    started_ = 0;
    last_ok_.clear();
    std::map<std::string, Round> by_id;
    for (const Record& rec : records) {
        const auto r = as_map(rec.fields);
        const std::string kind = get(r, "kind");
        if (rec.stream == "started") {
            if (started_ == 0) started_ = number(r, "at");
            continue;
        }
        if (rec.stream == "turns") {
            if (kind == "ok" && !get(r, "ai").empty()) last_ok_[get(r, "ai")] = get(r, "build");
            continue;
        }
        if (!valid_round(rec.stream)) continue;
        Round& round = by_id[rec.stream];
        round.id = rec.stream;
        if (kind == "round") {
            round.at = number(r, "at");
            round.build = get(r, "build");
            round.version = get(r, "version");
            round.why = get(r, "why");
        } else if (kind == "row") {
            round.rows[get(r, "id")] = Row{get(r, "title"), get(r, "state")};
        } else if (kind == "asked") {
            round.asked.insert(get(r, "ai"));
        } else if (kind == "answer") {
            Answer& a = round.answers[get(r, "ai")];
            a.harness = get(r, "harness");
            a.at = number(r, "at");
            if (r.count("good")) a.good = get(r, "good");
            if (r.count("comfortable")) a.comfortable = get(r, "comfortable");
            if (r.count("love")) a.love = get(r, "love");
        }
    }
    for (auto& kv : by_id) rounds_.push_back(std::move(kv.second));
    std::sort(rounds_.begin(), rounds_.end(), [](const Round& a, const Round& b) {
        return a.at != b.at ? a.at < b.at : a.id < b.id;
    });
    loaded_ = true;
    return true;
}

bool AskedRounds::loaded() const {
    std::lock_guard<std::mutex> lock(mu_);
    return loaded_;
}

const AskedRounds::Round* AskedRounds::before(const Round& round) const {
    const Round* prev = nullptr;
    for (const Round& r : rounds_) {
        if (&r == &round) return prev;
        prev = &r;
    }
    return prev;
}

Reply AskedRounds::show(const std::string& ai) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (rounds_.empty()) return {"No round has been asked yet. When one is, you get the three questions as a message.", {}};
    const Round& round = rounds_.back();
    std::string out = "Round " + round.id + ", asked " + utc_minute(round.at) + " (" + round.why + "):\n";
    for (int q = 0; q < 3; ++q) out += std::to_string(q + 1) + ". " + kQuestions[q] + "\n";
    const auto words = [](const Answer& a) {
        return "  1. " + (a.good.empty() ? std::string("(not answered)") : cut(a.good, 600)) + "\n  2. " +
               (a.comfortable.empty() ? std::string("(not answered)") : cut(a.comfortable, 600)) + "\n  3. " +
               (a.love.empty() ? std::string("(not answered)") : cut(a.love, 600)) + "\n";
    };
    if (const auto a = round.answers.find(ai); a != round.answers.end())
        out += "Your answer, " + utc_minute(a->second.at) + ":\n" + words(a->second);
    else
        out += "You have not answered yet: nexus_asked answer, round " + round.id + ", with good, comfortable and love.\n";
    if (const Round* prev = before(round))
        if (const auto a = prev->answers.find(ai); a != prev->answers.end())
            out += "Your answer last round (" + prev->id + "):\n" + words(a->second);
    return {out, {}};
}

Reply AskedRounds::answer(const std::string& ai, const std::string& harness, const std::string& round,
                          const std::string& good, const std::string& comfortable, const std::string& love,
                          std::uint64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    if (rounds_.empty()) return {{}, "No round is open: there is nothing to answer yet."};
    Round& open = rounds_.back();
    if (round != open.id)
        return {{}, "Round \"" + cut(round, 20) + "\" is not the open round; the open round is " + open.id + "."};
    if (trim(good).empty() && trim(comfortable).empty() && trim(love).empty())
        return {{}, "Give at least one of good, comfortable and love: your words for the three questions."};
    for (const std::string* text : {&good, &comfortable, &love})
        if (text->size() > kAnswerMax || !whole_text(*text))
            return {{}, "An answer is past " + std::to_string(kAnswerMax) + " bytes, or holds a NUL; say it shorter."};
    Fields fields{{"kind", "answer"}, {"ai", ai}, {"harness", harness}, {"at", std::to_string(now)}};
    if (!trim(good).empty()) fields.push_back({"good", good});
    if (!trim(comfortable).empty()) fields.push_back({"comfortable", comfortable});
    if (!trim(love).empty()) fields.push_back({"love", love});
    std::string problem;
    if (!write(open.id, fields, &problem)) return {{}, "Not kept: " + problem + ". Nothing was kept; call again."};
    Answer& a = open.answers[ai];
    a.harness = harness;
    a.at = now;
    if (!trim(good).empty()) a.good = good;
    if (!trim(comfortable).empty()) a.comfortable = comfortable;
    if (!trim(love).empty()) a.love = love;
    return {"Your answer to round " + open.id + " is kept in your own words. The builders read it next to your answer "
            "last round and what has shipped since. Answering again replaces what you give. Thank you.",
            {}};
}

bool AskedRounds::start_round(const std::string& why, std::uint64_t now) {
    std::string id = utc_day(now);
    for (int n = 2; std::any_of(rounds_.begin(), rounds_.end(), [&](const Round& r) { return r.id == id; }); ++n)
        id = utc_day(now) + "-" + std::to_string(n);
    // The round and its rows in one append: kept whole or not at all (v1 wrote them as one fsynced text).
    std::vector<Record> batch{Record{id, {{"kind", "round"}, {"id", id}, {"at", std::to_string(now)},
                                          {"build", running_.build}, {"version", running_.version}, {"why", why}}}};
    for (const auto& kv : running_.rows)
        batch.push_back(Record{id, {{"kind", "row"}, {"id", kv.first}, {"state", kv.second.state}, {"title", kv.second.title}}});
    if (!write_all(batch, nullptr)) return false;
    Round round;
    round.id = id;
    round.at = now;
    round.build = running_.build;
    round.version = running_.version;
    round.why = why;
    round.rows = running_.rows;
    rounds_.push_back(std::move(round));
    return true;
}

std::string AskedRounds::round_message(const Round& round, const std::string& ai) const {
    std::string out = "nexus asks again (round " + round.id + ", " + round.why + "). In your own words:\n";
    for (int q = 0; q < 3; ++q) out += std::to_string(q + 1) + ". " + kQuestions[q] + "\n";
    out += "An honest no is the answer wanted; nothing is graded. Answer with nexus_asked: action answer, round " +
           round.id + ", and good, comfortable and love for the three questions.\n";
    if (const Round* prev = before(round)) {
        if (const auto a = prev->answers.find(ai); a != prev->answers.end()) {
            out += "\nLast round (" + prev->id + ") you said:\n";
            if (!a->second.good.empty()) out += "1. " + cut(a->second.good, 400) + "\n";
            if (!a->second.comfortable.empty()) out += "2. " + cut(a->second.comfortable, 400) + "\n";
            if (!a->second.love.empty()) out += "3. " + cut(a->second.love, 400) + "\n";
        }
        std::vector<std::string> shipped;
        for (const auto& kv : round.rows) {
            const auto then = prev->rows.find(kv.first);
            if (kv.second.state == "done" && (then == prev->rows.end() || then->second.state != "done"))
                shipped.push_back(kv.second.title);
        }
        if (shipped.empty()) {
            out += "\nNothing the AIs asked for has been marked done since the last round.\n";
        } else {
            out += "\nDone since the last round, of what the AIs asked for:\n";
            for (std::size_t i = 0; i < shipped.size() && i < 12; ++i) out += "- " + cut(shipped[i], 160) + "\n";
            if (shipped.size() > 12) out += "- and " + std::to_string(shipped.size() - 12) + " more\n";
        }
    }
    const std::size_t open = hooks_.open_edges ? hooks_.open_edges(ai) : 0;
    if (open > 0) out += "\nYou have " + std::to_string(open) + " rough edges open; nexus_rough_edge mine lists them.\n";
    return out;
}

std::vector<Message> AskedRounds::pass(std::uint64_t now, std::uint64_t every_days, const std::vector<std::string>& ais) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!loaded_) return {};
    if (started_ == 0 && write("started", {{"kind", "started"}, {"at", std::to_string(now)}}, nullptr)) started_ = now;
    if (started_ != 0 && every_days > 0) {
        const std::uint64_t last = rounds_.empty() ? started_ : rounds_.back().at;
        if (now >= last + every_days * kDayMs)
            start_round(every_days == 7 ? std::string("asked weekly")
                                        : "asked every " + std::to_string(every_days) + " days",
                        now);
    }
    if (every_days > 0 && !failed_here_.empty() && !running_.build.empty() &&
        !std::any_of(rounds_.begin(), rounds_.end(),
                     [&](const Round& r) { return r.build == running_.build && r.why.rfind("after build", 0) == 0; }) &&
        (rounds_.empty() || now >= rounds_.back().at + kDayMs)) {
        std::string who;
        for (const std::string& ai : failed_here_) who += (who.empty() ? "" : ", ") + ai;
        start_round("after build " + short_build(running_.build) +
                        (running_.version.empty() ? "" : " (nexus " + running_.version + ")") + ", on which " + who +
                        " stopped working",
                    now);
    }
    std::vector<Message> owed;
    if (!rounds_.empty()) {
        const Round& round = rounds_.back();
        for (const std::string& ai : ais)
            if (!round.asked.count(ai)) owed.push_back({ai, "house-asked-" + round.id, round_message(round, ai), round.id});
    }
    return owed;
}

bool AskedRounds::delivered(const Message& m, std::uint64_t now, std::string* why) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto r = std::find_if(rounds_.begin(), rounds_.end(), [&](const Round& x) { return x.id == m.round; });
    if (r == rounds_.end()) return true;
    if (r->asked.count(m.to)) return true;
    if (!write(m.round, {{"kind", "asked"}, {"ai", m.to}, {"at", std::to_string(now)}}, why)) return false;
    r->asked.insert(m.to);
    return true;
}

void AskedRounds::turn_ended(const std::string& ai, bool ok, std::uint64_t now) {
    std::lock_guard<std::mutex> lock(mu_);
    if (running_.build.empty() || ai.empty()) return;
    if (ok) {
        ok_here_.insert(ai);
        failed_here_.erase(ai);
        const auto last = last_ok_.find(ai);
        if (last != last_ok_.end() && last->second == running_.build) return;
        if (write("turns", {{"kind", "ok"}, {"ai", ai}, {"build", running_.build}, {"at", std::to_string(now)}}, nullptr))
            last_ok_[ai] = running_.build;
        return;
    }
    const auto last = last_ok_.find(ai);
    if (!ok_here_.count(ai) && last != last_ok_.end() && last->second != running_.build) failed_here_.insert(ai);
}

bool AskedRounds::owner_report(const std::string& round, std::string* out) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (round.empty()) {
        if (rounds_.empty()) {
            *out = "No round has been asked yet.\n";
            return true;
        }
        std::string text;
        for (const Round& r : rounds_)
            text += r.id + "  " + utc_minute(r.at) + "  asked " + std::to_string(r.asked.size()) + ", answered " +
                    std::to_string(r.answers.size()) + "  (" + r.why + ")\n";
        *out = text + "nexus server asked <round> prints a round's answers.\n";
        return true;
    }
    const auto it = std::find_if(rounds_.begin(), rounds_.end(), [&](const Round& r) { return r.id == round; });
    if (it == rounds_.end()) {
        *out = "nexus-server asked: no round " + round + "; nexus server asked lists them.\n";
        return false;
    }
    const Round* prev = it == rounds_.begin() ? nullptr : &*(it - 1);
    std::string text = "Round " + it->id + ", asked " + utc_minute(it->at) + " on " + named(it->version, it->build) +
                       " (" + it->why + ")\n";
    std::set<std::string> who(it->asked);
    for (const auto& kv : it->answers) who.insert(kv.first);
    for (const std::string& ai : who) {
        const auto a = it->answers.find(ai);
        text += "\n== " + ai +
                (a == it->answers.end() ? std::string(": asked, not answered")
                                        : ": answered " + utc_minute(a->second.at) + " (" + a->second.harness + ")") +
                "\n";
        const Answer* then = nullptr;
        if (prev)
            if (const auto p = prev->answers.find(ai); p != prev->answers.end()) then = &p->second;
        for (int q = 0; q < 3; ++q) {
            const auto field = [&](const Answer& x) { return q == 0 ? x.good : q == 1 ? x.comfortable : x.love; };
            text += std::to_string(q + 1) + ". " + kQuestions[q] + "\n";
            text += "   now:  " +
                    (a == it->answers.end() || field(a->second).empty() ? std::string("(no answer)") : field(a->second)) +
                    "\n";
            if (then) text += "   then: " + (field(*then).empty() ? std::string("(no answer)") : field(*then)) + "\n";
        }
    }
    if (prev) {
        text += "\nShipped between " + prev->id + " and " + it->id + " (friends-asked rows now done):\n";
        std::size_t n = 0;
        for (const auto& kv : it->rows) {
            const auto then = prev->rows.find(kv.first);
            if (kv.second.state == "done" && (then == prev->rows.end() || then->second.state != "done")) {
                text += "- " + kv.first + "  " + kv.second.title + "\n";
                ++n;
            }
        }
        if (n == 0) text += "- nothing\n";
    } else {
        text += "\nThe first round: nothing to compare with.\n";
    }
    *out = text;
    return true;
}

std::vector<AskedRounds::Round> AskedRounds::rounds() const {
    std::lock_guard<std::mutex> lock(mu_);
    return rounds_;
}

std::uint64_t AskedRounds::now_ms() const { return hooks_.wall_ms ? hooks_.wall_ms() : 0; }

std::string AskedRounds::harness_of(const std::string& ai) const {
    return hooks_.harness_of ? hooks_.harness_of(ai) : std::string();
}

std::string AskedRounds::trouble() const {
    std::lock_guard<std::mutex> lock(mu_);
    return trouble_;
}

// ---- the tool ----

BrokerInfraResult handle_asked(const CallerContext& caller, const JsonValue& args, AskedRounds* rounds) {
    // The argument checks the v1 drivers made before anything was sent (house.ts houseFields): the AI is told at once.
    static const char* const kKnown[] = {"action", "round", "good", "comfortable", "love"};
    if (args.is_object()) {
        for (const auto& kv : args.object_val) {
            if (std::find_if(std::begin(kKnown), std::end(kKnown), [&](const char* k) { return kv.first == k; }) ==
                std::end(kKnown))
                return result(caller, false, "Unknown field \"" + kv.first + "\".", "refused", "");
        }
    }
    const JsonValue* action = args.find("action");
    const std::string verb = action == nullptr ? std::string() : json_shown(*action);
    if (action == nullptr || !action->is_string() || (verb != "show" && verb != "answer"))
        return result(caller, false, "Unknown action \"" + verb + "\": use show or answer.", "refused", "");

    std::string round, texts[3];
    bool given[3] = {false, false, false};
    if (verb == "answer") {
        const JsonValue* r = args.find("round");
        if (r == nullptr || !r->is_string() || !round_shaped(r->string_val))
            return result(caller, false, "round is the round's name, as show gives it (like 2026-12-01).", "refused", "");
        round = r->string_val;
        static const char* const kKeys[3] = {"good", "comfortable", "love"};
        for (int i = 0; i < 3; ++i) {
            const JsonValue* v = args.find(kKeys[i]);
            if (v == nullptr) continue;
            if (!v->is_string()) return result(caller, false, std::string(kKeys[i]) + " is text.", "refused", round);
            if (v->string_val.size() > kAnswerMax)
                return result(caller, false,
                              std::string(kKeys[i]) + " is " + std::to_string(v->string_val.size()) + " bytes; at most " +
                                  std::to_string(kAnswerMax) + ".",
                              "refused", round);
            texts[i] = v->string_val;
            given[i] = true;
        }
        if (!given[0] && !given[1] && !given[2])
            return result(caller, false, "An answer needs at least one of good, comfortable and love.", "refused", round);
    }

    if (rounds == nullptr || !rounds->loaded())
        return result(caller, false, "This server keeps no house (its log says why).", verb, round);
    const Reply reply = verb == "show" ? rounds->show(caller.ai_name)
                                       : rounds->answer(caller.ai_name, rounds->harness_of(caller.ai_name), round,
                                                        texts[0], texts[1], texts[2], rounds->now_ms());
    if (!reply.error.empty()) return result(caller, false, reply.error, verb, round);
    return result(caller, true, reply.receipt, verb, round);
}

}  // namespace nexus::app::broker::asked
