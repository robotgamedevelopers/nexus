#include "config.hpp"
#include "capabilities.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nexus::config {
namespace {

constexpr const char* kStateFile = "state.json";
constexpr const char* kJournalFile = "history.jsonl";

bool decode_string_map(const Json* j, bool& has_map, std::map<std::string, std::string>& out) {
    out.clear();
    if (j == nullptr || j->kind == JsonKind::Null) {
        has_map = false;
        return true;
    }
    if (j->kind != JsonKind::Object) return false;
    has_map = true;
    for (const auto& kv : j->obj) {
        if (kv.second.kind != JsonKind::String) return false;
        out[kv.first] = kv.second.str;
    }
    return true;
}

bool decode_history_entry(const Json& j, HistoryEntry& out) {
    if (j.kind != JsonKind::Object) return false;
    if (const Json* v = j.find_ci("ID")) {
        if (v->kind == JsonKind::Int) out.id = v->int_val;
        else if (v->kind != JsonKind::Null) return false;
    }
    if (const Json* v = j.find_ci("At")) {
        if (v->kind == JsonKind::String) out.at = v->str;
        else if (v->kind != JsonKind::Null) return false;
    }
    if (const Json* v = j.find_ci("Actor")) {
        if (v->kind == JsonKind::String) out.actor = v->str;
        else if (v->kind != JsonKind::Null) return false;
    }
    if (const Json* v = j.find_ci("Kind")) {
        if (v->kind == JsonKind::String) out.kind = v->str;
        else if (v->kind != JsonKind::Null) return false;
    }
    if (const Json* v = j.find_ci("Name")) {
        if (v->kind == JsonKind::String) out.name = v->str;
        else if (v->kind != JsonKind::Null) return false;
    }
    if (const Json* v = j.find_ci("Op")) {
        if (v->kind == JsonKind::String) out.op = v->str;
        else if (v->kind != JsonKind::Null) return false;
    }
    if (!decode_string_map(j.find_ci("Before"), out.has_before, out.before)) return false;
    if (!decode_string_map(j.find_ci("After"), out.has_after, out.after)) return false;
    return true;
}

std::string encode_history_entry_line(const HistoryEntry& h) {
    auto opt_map = [](bool has, const std::map<std::string, std::string>& m) -> Json {
        if (!has) return Json::make_null();
        Json o = Json::make_object();
        for (const auto& kv : m) o.obj.emplace_back(kv.first, Json::make_string(kv.second));
        return o;
    };
    Json j = Json::make_object({
        {"ID", Json::make_int(h.id)},
        {"At", Json::make_string(h.at)},
        {"Actor", Json::make_string(h.actor)},
        {"Kind", Json::make_string(h.kind)},
        {"Name", Json::make_string(h.name)},
        {"Op", Json::make_string(h.op)},
        {"Before", opt_map(h.has_before, h.before)},
        {"After", opt_map(h.has_after, h.after)},
    });
    return json_dump(j, false, false) + "\n";
}

std::string encode_local_store(const LocalStore& st) {
    Json rows_obj = Json::make_object();
    for (const auto& kr : st.rows) {
        Json kmap = Json::make_object();
        for (const auto& rr : kr.second) {
            Json fmap = Json::make_object();
            for (const auto& fv : rr.second.f) {
                fmap.obj.emplace_back(fv.first, Json::make_string(fv.second));
            }
            Json rj = Json::make_object({
                {"Name", Json::make_string(rr.second.name)},
                {"F", std::move(fmap)},
                {"Created", Json::make_string(rr.second.created)},
                {"Updated", Json::make_string(rr.second.updated)},
            });
            kmap.obj.emplace_back(rr.first, std::move(rj));
        }
        rows_obj.obj.emplace_back(kr.first, std::move(kmap));
    }
    std::vector<std::pair<std::string, Json>> fields;
    fields.emplace_back("Rows", std::move(rows_obj));
    if (!st.entries_inline.empty()) {
        Json arr = Json::make_array();
        for (const auto& e : st.entries_inline) {
            Json ej;
            std::string err;
            (void)json_parse(encode_history_entry_line(e), ej, err);
            arr.arr.push_back(std::move(ej));
        }
        fields.emplace_back("Entries", std::move(arr));
    }
    if (st.journal != 0) fields.emplace_back("Journal", Json::make_int(st.journal));
    if (st.next_id != 0) fields.emplace_back("NextID", Json::make_int(st.next_id));
    return json_dump(Json::make_object(std::move(fields)), false, false) + "\n";
}

Status open_journal(const std::string& dir, int flags, int& out_fd) {
    const std::string path = dir + "/" + kJournalFile;
    const int fd = ::open(path.c_str(), flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) return Status::Error(std::strerror(errno));
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        const int saved = errno;
        ::close(fd);
        return Status::Error(std::strerror(saved));
    }
    if (!S_ISREG(st.st_mode) || (st.st_mode & 0022) != 0 || st.st_uid != ::geteuid()) {
        ::close(fd);
        return Status::Error(path + " is not a file of this login's that only it can write");
    }
    out_fd = fd;
    return Status::Ok();
}

bool read_exact_fd(int fd, size_t len, std::string& out) {
    out.assign(len, '\0');
    size_t got = 0;
    while (got < len) {
        const ssize_t n = ::read(fd, &out[got], len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool pwrite_all(int fd, std::string_view data, off_t offset) {
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::pwrite(fd, data.data() + sent, data.size() - sent,
                                   offset + static_cast<off_t>(sent));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool write_all_fd(int fd, std::string_view data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::write(fd, data.data() + sent, data.size() - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

Status sync_dir(const std::string& dir) {
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return Status::Error(std::strerror(errno));
    const int rc = ::fsync(fd);
    const int saved = errno;
    ::close(fd);
    if (rc != 0) return Status::Error(std::strerror(saved));
    return Status::Ok();
}

Status write_state(const std::string& dir, const LocalStore& st) {
    std::string tmpl = dir + "/.config-XXXXXX";
    std::vector<char> path_buf(tmpl.begin(), tmpl.end());
    path_buf.push_back('\0');
    const int fd = ::mkstemp(path_buf.data());
    if (fd < 0) return Status::Error(std::strerror(errno));
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    const std::string tmp_path(path_buf.data());

    const std::string payload = encode_local_store(st);
    bool ok = write_all_fd(fd, payload) && (::fsync(fd) == 0);
    const int saved = errno;
    if (::close(fd) != 0 && ok) {
        ok = false;
    }
    if (!ok) {
        ::unlink(tmp_path.c_str());
        return Status::Error(std::strerror(saved));
    }
    const std::string dst = dir + "/" + kStateFile;
    if (::rename(tmp_path.c_str(), dst.c_str()) != 0) {
        const int rerr = errno;
        ::unlink(tmp_path.c_str());
        return Status::Error(std::strerror(rerr));
    }
    return sync_dir(dir);
}

void with_reason(const std::map<std::string, std::string>& before_in,
                 const std::map<std::string, std::string>& after_in,
                 bool has_before, bool has_after,
                 const std::string& reason,
                 std::map<std::string, std::string>& before_out,
                 std::map<std::string, std::string>& after_out) {
    before_out = before_in;
    after_out = after_in;
    if (reason.empty()) return;
    if (has_after) {
        after_out["reason"] = reason;
    } else if (has_before) {
        before_out["reason"] = reason;
    }
}

}  // namespace

Status open_local(const std::string& dir, LocalStore& out) {
    out = LocalStore{};
    out.dir = dir;
    std::string raw;
    std::string err;
    bool not_exist = false;
    const std::string path = dir + "/" + kStateFile;
    if (!capabilities_read_owned(path, 256ULL << 20, raw, err, not_exist)) {
        if (not_exist) return Status::Ok();
        return Status::Error(err);
    }
    Json j;
    if (!json_parse(raw, j, err) || j.kind != JsonKind::Object) {
        return Status::Error("invalid config store");
    }
    const Json* jrows = j.find_ci("Rows");
    if (jrows == nullptr || jrows->kind != JsonKind::Object) {
        return Status::Error("invalid config store");
    }
    for (const auto& kkv : jrows->obj) {
        if (kkv.second.kind == JsonKind::Null) {
            out.rows[kkv.first] = {};
            continue;
        }
        if (kkv.second.kind != JsonKind::Object) return Status::Error("invalid config store");
        auto& kmap = out.rows[kkv.first];
        for (const auto& rkv : kkv.second.obj) {
            if (rkv.second.kind != JsonKind::Object) return Status::Error("invalid config store");
            Row r;
            if (const Json* nm = rkv.second.find_ci("Name")) {
                if (nm->kind == JsonKind::String) r.name = nm->str;
                else if (nm->kind != JsonKind::Null) return Status::Error("invalid config store");
            }
            bool has_f = false;
            if (!decode_string_map(rkv.second.find_ci("F"), has_f, r.f)) {
                return Status::Error("invalid config store");
            }
            if (const Json* cr = rkv.second.find_ci("Created")) {
                if (cr->kind == JsonKind::String) r.created = cr->str;
                else if (cr->kind != JsonKind::Null) return Status::Error("invalid config store");
            }
            if (const Json* up = rkv.second.find_ci("Updated")) {
                if (up->kind == JsonKind::String) r.updated = up->str;
                else if (up->kind != JsonKind::Null) return Status::Error("invalid config store");
            }
            kmap[rkv.first] = std::move(r);
        }
    }
    if (const Json* jen = j.find_ci("Entries")) {
        if (jen->kind == JsonKind::Array) {
            for (const auto& ej : jen->arr) {
                HistoryEntry he;
                if (!decode_history_entry(ej, he)) return Status::Error("invalid config store");
                out.entries_inline.push_back(std::move(he));
            }
        } else if (jen->kind != JsonKind::Null) {
            return Status::Error("invalid config store");
        }
    }
    if (const Json* jnl = j.find_ci("Journal")) {
        if (jnl->kind == JsonKind::Int) out.journal = jnl->int_val;
        else if (jnl->kind != JsonKind::Null) return Status::Error("invalid config store");
    }
    if (const Json* jnid = j.find_ci("NextID")) {
        if (jnid->kind == JsonKind::Int) out.next_id = jnid->int_val;
        else if (jnid->kind != JsonKind::Null) return Status::Error("invalid config store");
    }
    if (out.journal < 0 || out.next_id < 0) return Status::Error("invalid config store");
    return Status::Ok();
}

Status LocalStore::load_entries(std::vector<HistoryEntry>& out) {
    if (read_) {
        out = cached_history_;
        return Status::Ok();
    }
    out = entries_inline;
    if (journal > 0) {
        int fd = -1;
        Status s = open_journal(dir, O_RDONLY, fd);
        if (!s.ok()) return s;
        std::string raw;
        const bool ok = read_exact_fd(fd, static_cast<size_t>(journal), raw);
        ::close(fd);
        if (!ok) {
            return Status::Error("invalid config store: the history journal is shorter than its committed length");
        }
        if (raw.back() != '\n') {
            return Status::Error(
                "invalid config store: the history journal's committed part ends inside an entry");
        }
        size_t pos = 0;
        const size_t end = raw.size() - 1;
        while (pos <= end) {
            size_t nl = raw.find('\n', pos);
            if (nl == std::string::npos || nl > end) nl = end;
            const std::string_view line(raw.data() + pos, nl - pos);
            Json ej;
            std::string err;
            HistoryEntry h;
            if (!json_parse(line, ej, err) || !decode_history_entry(ej, h)) {
                return Status::Error("invalid config store: a history journal entry is not one");
            }
            out.push_back(std::move(h));
            if (nl == end) break;
            pos = nl + 1;
        }
    }
    cached_history_ = out;
    read_ = true;
    return Status::Ok();
}

Status LocalStore::list(const Kind& k, std::vector<Row>& out) {
    out.clear();
    auto kit = rows.find(k.name);
    if (kit != rows.end()) {
        out.reserve(kit->second.size());
        for (const auto& kv : kit->second) out.push_back(kv.second);
        std::sort(out.begin(), out.end(), [](const Row& a, const Row& b) { return a.name < b.name; });
    }
    return Status::Ok();
}

Status LocalStore::history(const HistoryQuery& q, std::vector<HistoryEntry>& out) {
    out.clear();
    std::vector<HistoryEntry> all;
    Status s = load_entries(all);
    if (!s.ok()) return s;
    for (size_t idx = all.size(); idx > 0; --idx) {
        const auto& h = all[idx - 1];
        Timestamp t;
        if (!parse_rfc3339(h.at, t)) {
            return Status::Error("invalid history timestamp: " + h.at);
        }
        if ((!q.kind.empty() && h.kind != q.kind) || (!q.name.empty() && h.name != q.name) ||
            (q.has_since && t < q.since)) {
            continue;
        }
        out.push_back(h);
        if (q.limit > 0 && static_cast<int>(out.size()) == q.limit) break;
    }
    return Status::Ok();
}

Status LocalStore::friend_cursor(int64_t& out) {
    std::vector<HistoryEntry> all;
    Status s = load_entries(all);
    if (!s.ok()) return s;
    for (size_t idx = all.size(); idx > 0; --idx) {
        const auto& h = all[idx - 1];
        if (h.kind == "friend" || h.kind == "harness") {
            out = h.id;
            return Status::Ok();
        }
    }
    out = 0;
    return Status::Ok();
}

Status LocalStore::watch_friends(const std::function<Status(const Json&)>& emit) {
    std::map<std::string, std::string> providers;
    if (auto hit = rows.find("harness"); hit != rows.end()) {
        for (const auto& kv : hit->second) {
            auto dit = kv.second.f.find("display_name");
            providers[kv.first] = (dit == kv.second.f.end()) ? "" : dit->second;
        }
    }
    Json friends_obj = Json::make_object();
    if (auto fit = rows.find("friend"); fit != rows.end()) {
        for (const auto& kv : fit->second) {
            auto getf = [&](const char* fn) -> std::string {
                auto it = kv.second.f.find(fn);
                return (it == kv.second.f.end()) ? "" : it->second;
            };
            const std::string h = getf("harness");
            std::string display;
            auto pit = providers.find(h);
            if (pit != providers.end()) {
                display = pit->second;
            } else {
                display = h;
                providers[h] = h;
            }
            friends_obj.obj.emplace_back(
                kv.first,
                Json::make_object({
                    {"display_name", Json::make_string(display)},
                    {"enabled", Json::make_bool(getf("enabled") == "true")},
                    {"harness", Json::make_string(h)},
                    {"model", Json::make_string(getf("model"))},
                }));
        }
    }
    Json prov_obj = Json::make_object();
    for (const auto& kv : providers) {
        prov_obj.obj.emplace_back(kv.first, Json::make_string(kv.second));
    }
    return emit(Json::make_object({
        {"friends", std::move(friends_obj)},
        {"providers", std::move(prov_obj)},
    }));
}

Status LocalStore::constraints(std::string_view k, std::string_view op, std::string_view name,
                               const Row& after) const {
    auto getf = [](const Row& r, const char* fn) -> std::string {
        auto it = r.f.find(fn);
        return (it == r.f.end()) ? "" : it->second;
    };
    if (k == "machine" && op == "remove") {
        for (const char* kind : {"service", "model"}) {
            if (auto it = rows.find(kind); it != rows.end()) {
                for (const auto& kv : it->second) {
                    if (getf(kv.second, "machine") == name) {
                        return Status::Refused(std::string(kind) + " " + kv.second.name +
                                               " still references machine " + std::string(name));
                    }
                }
            }
        }
    }
    if (k == "service" && op != "remove") {
        const std::string mach = getf(after, "machine");
        auto mit = rows.find("machine");
        if (mit == rows.end() || mit->second.find(mach) == mit->second.end()) {
            return Status::Refused("unknown machine " + mach);
        }
    }
    if (k == "rented" && op != "remove") {
        if (auto rit = rows.find("rented"); rit != rows.end()) {
            const std::string ap = getf(after, "provider");
            const std::string apid = getf(after, "provider_id");
            const std::string asr = getf(after, "spot_request");
            for (const auto& kv : rit->second) {
                if (kv.first == name) continue;
                const std::string rpid = getf(kv.second, "provider_id");
                const std::string rsr = getf(kv.second, "spot_request");
                if ((!rpid.empty() && getf(kv.second, "provider") == ap && rpid == apid) ||
                    (!rsr.empty() && rsr == asr)) {
                    return Status::Refused("rented provider handle already recorded on " + kv.first);
                }
            }
        }
    }
    if (k == "model" && op != "remove") {
        const size_t sl = name.find('/');
        const std::string prov(sl == std::string_view::npos ? name : name.substr(0, sl));
        auto pit = rows.find("provider");
        if (pit == rows.end() || pit->second.find(prov) == pit->second.end()) {
            return Status::Refused("unknown provider " + prov);
        }
    }
    return Status::Ok();
}

Status LocalStore::write(const Kind& k, const std::string& op, const Row& before, const Row& after,
                         const std::string& actor, const std::string& reason, bool dry, int64_t& out_rev) {
    out_rev = 0;
    const std::string name = !after.name.empty() ? after.name : before.name;
    auto kit = rows.find(k.name);
    const bool exists = (kit != rows.end() && kit->second.find(name) != kit->second.end());
    if (exists != (op != "add")) {
        return Status::Refused("row changed or already exists");
    }
    Status cs = constraints(k.name, op, name, after);
    if (!cs.ok()) return cs;
    if (dry) return Status::Ok();

    const Timestamp now_ts = now_fn ? now_fn() : wall_now();
    const std::string when = format_rfc3339(now_ts, true);
    const int64_t id = (next_id != 0) ? next_id : (static_cast<int64_t>(entries_inline.size()) + 1);

    const bool has_before = (op != "add");
    const bool has_after = (op != "remove");
    std::map<std::string, std::string> hb, ha;
    with_reason(before.f, after.f, has_before, has_after, reason, hb, ha);
    HistoryEntry entry{id, when, actor, k.name, name, op, has_before, std::move(hb), has_after, std::move(ha)};

    std::string add;
    for (const auto& h : entries_inline) add += encode_history_entry_line(h);
    add += encode_history_entry_line(entry);

    bool created = false;
    int fd = -1;
    const std::string jpath = dir + "/" + kJournalFile;
    fd = ::open(jpath.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd >= 0) {
        created = true;
        struct stat st {};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0022) != 0 ||
            st.st_uid != ::geteuid()) {
            ::close(fd);
            return Status::Error(jpath + " is not a file of this login's that only it can write");
        }
    } else if (errno == EEXIST) {
        Status os = open_journal(dir, O_RDWR, fd);
        if (!os.ok()) return os;
    } else {
        return Status::Error(std::strerror(errno));
    }

    auto close_fd = [&]() {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    };

    if (::ftruncate(fd, static_cast<off_t>(journal)) != 0) {
        const int saved = errno;
        close_fd();
        return Status::Error(std::strerror(saved));
    }
    if (crash_at) {
        std::string cerr;
        if (!crash_at("truncated", cerr)) {
            close_fd();
            return Status::Error(cerr);
        }
    }
    if (!pwrite_all(fd, add, static_cast<off_t>(journal))) {
        const int saved = errno;
        close_fd();
        return Status::Error(std::strerror(saved));
    }
    if (crash_at) {
        std::string cerr;
        if (!crash_at("appended", cerr)) {
            close_fd();
            return Status::Error(cerr);
        }
    }
    if (::fsync(fd) != 0) {
        const int saved = errno;
        close_fd();
        return Status::Error(std::strerror(saved));
    }
    close_fd();
    if (created) {
        Status ds = sync_dir(dir);
        if (!ds.ok()) return ds;
    }
    if (crash_at) {
        std::string cerr;
        if (!crash_at("synced", cerr)) {
            return Status::Error(cerr);
        }
    }

    LocalStore next = *this;
    auto& krows = next.rows[k.name];
    if (op == "remove") {
        krows.erase(name);
    } else {
        Row wrote = after;
        wrote.name = name;
        wrote.created = before.created.empty() ? when : before.created;
        wrote.updated = when;
        krows[name] = std::move(wrote);
    }
    next.entries_inline.clear();
    next.journal = journal + static_cast<int64_t>(add.size());
    next.next_id = id + 1;
    Status ws = write_state(dir, next);
    if (!ws.ok()) return ws;
    if (read_) next.cached_history_.push_back(entry);
    *this = std::move(next);
    out_rev = id;
    return Status::Ok();
}

}  // namespace nexus::config
