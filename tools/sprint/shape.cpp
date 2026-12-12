#include "shape.hpp"
#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <sstream>

namespace nexus::sprint_tool {
namespace {

bool starts_with(const std::string& s, const char* prefix) {
    const std::size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::vector<std::string> split_lines_raw(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (;;) {
        const std::size_t nl = s.find('\n', start);
        if (nl == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, nl - start));
        start = nl + 1;
    }
    return out;
}

std::string trim_right_newlines(const std::string& s) {
    std::size_t n = s.size();
    while (n > 0 && s[n - 1] == '\n') --n;
    return s.substr(0, n);
}

std::string positional(const std::vector<std::string>& args) {
    for (const auto& a : args) {
        if (!starts_with(a, "-")) return a;
    }
    return {};
}

std::string kb_str(std::size_t n) {
    return std::to_string((n + 1023u) / 1024u) + " KB";
}

std::string capped(const std::string& verb, const std::string& out) {
    if (out.size() <= kSummaryCap) return out;
    const std::size_t pos = out.rfind('\n', kSummaryCap - 1);
    const std::size_t cut = (pos == std::string::npos) ? 0u : (pos + 1u);
    return out.substr(0, cut) + "nexus: " + verb + " printed " + kb_str(out.size()) +
           "; the first " + kb_str(cut) + " are above. full: true returns all of it.\n";
}

struct QueueParts {
    std::vector<std::string> head;
    std::vector<std::string> producers;
    std::string next;
};

QueueParts queue_lines(const std::string& out) {
    QueueParts q;
    FramedOutput f = framed(out);
    q.next = std::move(f.next);
    for (const auto& l : f.lines) {
        if (l.find(" stream=") != std::string::npos && l.find(" state=") != std::string::npos) {
            q.producers.push_back(l);
        } else if (q.producers.empty()) {
            q.head.push_back(l);
        }
    }
    return q;
}

std::string field_of(const std::string& line, const std::string& name) {
    const std::string prefix = name + "=";
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        if (i >= line.size()) break;
        const std::size_t start = i;
        while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        const std::string tok = line.substr(start, i - start);
        if (tok.size() >= prefix.size() && tok.compare(0, prefix.size(), prefix) == 0) {
            return tok.substr(prefix.size());
        }
    }
    return "-";
}

std::string count_line(const std::map<std::string, int>& counts) {
    if (counts.empty()) return "none";
    std::vector<std::pair<std::string, int>> items(counts.begin(), counts.end());
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(' ');
        out += items[i].first + "=" + std::to_string(items[i].second);
    }
    return out;
}

std::string queue_summary(const std::string& out) {
    const QueueParts q = queue_lines(out);
    std::map<std::string, int> by_state;
    std::map<std::string, int> by_stream;
    for (const auto& p : q.producers) {
        by_state[field_of(p, "state")]++;
        by_stream[field_of(p, "stream")]++;
    }
    std::ostringstream b;
    for (const auto& h : q.head) b << h << "\n";
    b << "queue: " << q.producers.size() << " producers not yet final (nova-sprint printed " << kb_str(out.size())
      << "; this is a summary)\n";
    b << "by state: " << count_line(by_state) << "\n";
    b << "by stream: " << count_line(by_stream) << "\n";
    const std::size_t shown = std::min(q.producers.size(), kQueueLines);
    b << "first " << shown << " in deal order:\n";
    for (std::size_t i = 0; i < shown; ++i) b << q.producers[i] << "\n";
    b << "nexus: full: true returns every line; args [\"--stream\",\"<s>\"] narrows it to one stream; show <card> reads one card.\n";
    if (!q.next.empty()) b << q.next << "\n";
    return capped("queue", b.str());
}

std::int64_t get_int_ci(const JsonValue& obj, const std::string& key, std::int64_t def = 0) {
    const JsonValue* v = json_find_ci(obj, key);
    if (!v) return def;
    if (v->is_int()) return v->i;
    if (v->is_number()) return static_cast<std::int64_t>(v->d);
    return def;
}

bool get_bool_ci(const JsonValue& obj, const std::string& key, bool def = false) {
    const JsonValue* v = json_find_ci(obj, key);
    return (v && v->is_bool()) ? v->b : def;
}

std::string get_str_ci(const JsonValue& obj, const std::string& key, const std::string& def = {}) {
    const JsonValue* v = json_find_ci(obj, key);
    return (v && v->is_string()) ? v->s : def;
}

std::string cmp_or(const std::string& v, const char* fallback) {
    return v.empty() ? std::string(fallback) : v;
}

}  // namespace

FramedOutput framed(const std::string& out) {
    FramedOutput f;
    f.lines = split_lines_raw(trim_right_newlines(out));
    if (!f.lines.empty() && starts_with(f.lines.back(), "next: ")) {
        f.next = std::move(f.lines.back());
        f.lines.pop_back();
    }
    return f;
}

BodyParts body_of(const std::string& out) {
    BodyParts res;
    FramedOutput f = framed(out);
    res.next = std::move(f.next);
    std::size_t start = f.lines.size();
    for (std::size_t i = 0; i < f.lines.size(); ++i) {
        if (f.lines[i] == "{") {
            start = i;
            break;
        }
    }
    if (start == f.lines.size()) return res;
    std::size_t end = f.lines.size();
    for (std::size_t i = f.lines.size(); i > start; --i) {
        if (f.lines[i - 1] == "}") {
            end = i - 1;
            break;
        }
    }
    if (end == f.lines.size()) return res;
    res.head.assign(f.lines.begin(), f.lines.begin() + static_cast<std::ptrdiff_t>(start));
    for (std::size_t i = start; i <= end; ++i) {
        if (i > start) res.object.push_back('\n');
        res.object += f.lines[i];
    }
    res.found = true;
    return res;
}

bool snapshot_summary(const std::string& out, std::string& summary_out) {
    const BodyParts bp = body_of(out);
    if (!bp.found) return false;
    JsonValue root;
    std::string err;
    if (!parse_json(bp.object, root, err) || !root.is_object()) return false;
    const std::int64_t epoch = get_int_ci(root, "Epoch", 0);
    if (epoch == 0) return false;
    const std::int64_t seq = get_int_ci(root, "Seq", 0);
    const std::int64_t policy = get_int_ci(root, "Policy", 0);
    const bool stopped = get_bool_ci(root, "Stopped", false);
    const std::string stop_reason = get_str_ci(root, "StopReason");

    std::ostringstream b;
    for (const auto& h : bp.head) b << h << "\n";
    b << "sprint epoch=" << epoch << " seq=" << seq << " policy=" << policy
      << " stopped=" << (stopped ? "true" : "false");
    if (!stop_reason.empty()) b << " reason=" << json_quote(stop_reason);
    b << " (a summary of show; nova-sprint printed " << kb_str(out.size()) << ")\n";

    std::string id_name, id_email;
    if (const JsonValue* id = json_find_ci(root, "Identity"); id && id->is_object()) {
        id_name = get_str_ci(*id, "Name");
        id_email = get_str_ci(*id, "Email");
    }
    if (!id_name.empty() || !id_email.empty()) {
        b << "identity: " << id_name << " <" << id_email << ">\n";
    } else {
        b << "identity: not set\n";
    }

    struct StreamInfo {
        std::string name;
        std::int64_t pos = 0;
        bool held = false;
    };
    std::vector<StreamInfo> streams;
    if (const JsonValue* sm = json_find_ci(root, "Streams"); sm && sm->is_object()) {
        for (const auto& kv : sm->obj) {
            StreamInfo si;
            si.name = kv.first;
            if (kv.second.is_object()) {
                si.pos = get_int_ci(kv.second, "pos", 0);
                si.held = get_bool_ci(kv.second, "held", false);
            }
            streams.push_back(std::move(si));
        }
    }
    std::sort(streams.begin(), streams.end(), [](const StreamInfo& a, const StreamInfo& b) {
        if (a.pos != b.pos) return a.pos < b.pos;
        return a.name < b.name;
    });
    b << "streams (" << streams.size() << "): ";
    for (std::size_t i = 0; i < streams.size(); ++i) {
        if (i > 0) b << ' ';
        b << streams[i].name;
        if (streams[i].held) b << "(held)";
    }
    b << "\n";

    std::vector<std::string> rows;
    if (const JsonValue* rm = json_find_ci(root, "Rows"); rm && rm->is_object()) {
        for (const auto& kv : rm->obj) {
            std::string role, state;
            bool held = false;
            if (kv.second.is_object()) {
                role = get_str_ci(kv.second, "role");
                state = get_str_ci(kv.second, "state");
                held = get_bool_ci(kv.second, "held", false);
            }
            std::string line = kv.first + ":" + cmp_or(role, "unhooked") + "/" + cmp_or(state, "-");
            if (held) line += "(held)";
            rows.push_back(std::move(line));
        }
    }
    std::sort(rows.begin(), rows.end());
    b << "rows (" << rows.size() << "): ";
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i > 0) b << ' ';
        b << rows[i];
    }
    b << "\n";

    std::map<std::string, int> producers, consumers;
    std::size_t card_count = 0;
    if (const JsonValue* cm = json_find_ci(root, "Cards"); cm && cm->is_object()) {
        card_count = cm->obj.size();
        for (const auto& kv : cm->obj) {
            std::string of, state;
            if (kv.second.is_object()) {
                of = get_str_ci(kv.second, "of");
                state = get_str_ci(kv.second, "state");
            }
            if (of.empty()) producers[state]++;
            else consumers[state]++;
        }
    }
    b << "cards (" << card_count << "): producers " << count_line(producers)
      << "; consumers " << count_line(consumers) << "\n";

    std::map<std::string, int> judgements;
    std::size_t j_count = 0;
    if (const JsonValue* jm = json_find_ci(root, "Judgements"); jm && jm->is_object()) {
        j_count = jm->obj.size();
        for (const auto& kv : jm->obj) {
            std::string state;
            if (kv.second.is_object()) state = get_str_ci(kv.second, "state");
            judgements[state]++;
        }
    }
    b << "judgements (" << j_count << "): " << count_line(judgements) << "\n";
    b << "nexus: full: true returns the whole snapshot; show <card|stream|row> reads one record; queue lists the producers in deal order.\n";
    if (!bp.next.empty()) b << bp.next << "\n";
    summary_out = capped("show", b.str());
    return true;
}

std::string shaped(const std::string& verb, const std::vector<std::string>& args, const std::string& out) {
    if (verb == "show") {
        const bool has_stitch = std::find(args.begin(), args.end(), "--stitch") != args.end();
        if (positional(args).empty() && !has_stitch) {
            std::string sum;
            if (snapshot_summary(out, sum)) return sum;
        }
        return capped(verb, out);
    }
    if (verb == "queue") {
        const QueueParts q = queue_lines(out);
        if (out.size() > kSummaryCap || q.producers.size() > kQueueLines) {
            return queue_summary(out);
        }
        return capped(verb, out);
    }
    return out;
}

bool identity_of(const std::string& out, Result& res_out) {
    const BodyParts bp = body_of(out);
    if (!bp.found) return false;
    JsonValue root;
    std::string err;
    if (!parse_json(bp.object, root, err) || !root.is_object()) return false;
    if (get_int_ci(root, "Epoch", 0) == 0) return false;
    std::string name, email;
    if (const JsonValue* id = json_find_ci(root, "Identity"); id && id->is_object()) {
        name = get_str_ci(*id, "Name");
        email = get_str_ci(*id, "Email");
    }
    if (name.empty() && email.empty()) {
        res_out.output =
            "SPRINT REFUSED identity: the sprint has no commit identity; the coordinator sets it: "
            "nova-sprint identity --name \"<git user.name>\" --email \"<git user.email>\" --reason \"<why>\"\n";
        res_out.code = 1;
        return true;
    }
    std::string text = "IDENTITY " + name + " <" + email + ">\n";
    if (!bp.next.empty()) text += bp.next + "\n";
    res_out.output = std::move(text);
    res_out.code = 0;
    return true;
}

}  // namespace nexus::sprint_tool
