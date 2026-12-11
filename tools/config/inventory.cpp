#include "config.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>

namespace nexus::config {
namespace {

constexpr const char* kServiceLogDir = "~/.local/state/nova/services";

std::string getf(const Row& r, std::string_view key) {
    auto it = r.f.find(std::string(key));
    return (it == r.f.end()) ? "" : it->second;
}

bool iequals_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

Json unsafe_json(std::string_view s) {
    return Json::make_object({{"__ansible_unsafe", Json::make_string(std::string(s))}});
}

std::vector<std::string> split_comma(std::string_view s) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (true) {
        const size_t next = s.find(',', pos);
        if (next == std::string_view::npos) {
            out.emplace_back(s.substr(pos));
            break;
        }
        out.emplace_back(s.substr(pos, next - pos));
        pos = next + 1;
    }
    return out;
}

}  // namespace

Json InvService::to_json() const {
    Json argv_j = Json::make_array();
    for (const auto& a : argv) argv_j.arr.push_back(unsafe_json(a));
    Json keys_j = Json::make_array();
    for (const auto& k : keys) keys_j.arr.push_back(Json::make_string(k));
    Json env_j = Json::make_object();
    for (const auto& kv : env) env_j.obj.emplace_back(kv.first, unsafe_json(kv.second));
    return Json::make_object({
        {"name", Json::make_string(name)},
        {"argv", std::move(argv_j)},
        {"seat", Json::make_string(seat)},
        {"keys", std::move(keys_j)},
        {"every", Json::make_int(every)},
        {"keepalive", Json::make_bool(keepalive)},
        {"enabled", Json::make_bool(enabled)},
        {"env", std::move(env_j)},
        {"log", unsafe_json(log)},
    });
}

Json Inventory::to_json() const {
    auto group_json = [](const std::vector<std::string>& hosts) {
        Json arr = Json::make_array();
        for (const auto& h : hosts) arr.arr.push_back(Json::make_string(h));
        return Json::make_object({{"hosts", std::move(arr)}});
    };
    Json hv_obj = Json::make_object();
    for (const auto& kv : hostvars) hv_obj.obj.emplace_back(kv.first, kv.second);
    return Json::make_object({
        {"_meta", Json::make_object({{"hostvars", std::move(hv_obj)}})},
        {"all", group_json(all)},
        {"bench", group_json(bench)},
        {"runner", group_json(runner)},
        {"services", group_json(services)},
        {"windows", group_json(windows)},
    });
}

Status build_inventory(const std::vector<Row>& machines, const std::vector<Row>& services,
                       std::string_view local_host, Inventory& out) {
    out = Inventory{};
    std::map<std::string, std::vector<InvService>> by_machine;
    const Kind* svc_kind = find_kind("service");
    const Kind* mach_kind = find_kind("machine");

    for (const auto& l : services) {
        const std::string bad_f = templated_field("service", l);
        if (!bad_f.empty()) {
            return Status::Refused("service " + l.name + " has a " + bad_f +
                                   " Ansible would run as a template or that leaves its line; run: nova-config service set " +
                                   l.name + " --" + bad_f + " <value>");
        }
        for (const char* fn : {"argv", "env", "every"}) {
            std::string dummy;
            Status s = svc_kind->find_field(fn).canonical(getf(l, fn), dummy);
            if (!s.ok()) {
                return Status::Refused("service " + l.name + " has corrupt " + fn + " (" + s.msg +
                                       "); run: nova-config service set " + l.name + " --" + fn + " <value>");
            }
        }
        InvService il;
        il.name = l.name;
        il.seat = getf(l, "seat");
        il.log = getf(l, "log");
        if (il.log.empty()) il.log = std::string(kServiceLogDir) + "/" + l.name + ".log";
        {
            Json j;
            std::string err;
            if (json_parse(getf(l, "argv"), j, err) && j.kind == JsonKind::Array) {
                for (const auto& el : j.arr) {
                    if (el.kind == JsonKind::String) il.argv.push_back(el.str);
                }
            }
            if (json_parse(getf(l, "env"), j, err) && j.kind == JsonKind::Object) {
                for (const auto& kv : j.obj) {
                    if (kv.second.kind == JsonKind::String) il.env[kv.first] = kv.second.str;
                }
            }
        }
        const std::string keys = getf(l, "keys");
        if (!keys.empty()) il.keys = split_comma(keys);
        il.every = static_cast<int>(std::strtol(getf(l, "every").c_str(), nullptr, 10));
        il.keepalive = (getf(l, "keepalive") == "true");
        il.enabled = (getf(l, "enabled") == "true");
        by_machine[getf(l, "machine")].push_back(std::move(il));
    }

    const auto clashes = admin_clashes(machines, "");
    if (!clashes.empty()) {
        return Status::Refused(clashes[0].msg + "; run: nova-config machine set " + clashes[0].machine +
                               " --windows_admin_runners <value>");
    }

    for (const auto& r : machines) {
        const std::string& m = r.name;
        const std::string bad_f = templated_field("machine", r);
        if (!bad_f.empty()) {
            return Status::Refused("machine " + m + " has a " + bad_f +
                                   " Ansible would run as a template or that leaves its line; run: nova-config machine set " +
                                   m + " --" + bad_f + " <value>");
        }
        out.all.push_back(m);
        const int runners = static_cast<int>(std::strtol(getf(r, "runners").c_str(), nullptr, 10));

        // Build hostvars as sorted object (map).
        std::map<std::string, Json> hv;
        hv["ansible_host"] = Json::make_string(m);
        hv["runners"] = Json::make_int(runners);
        {
            Json svcs = Json::make_array();
            for (const auto& il : by_machine[m]) svcs.arr.push_back(il.to_json());
            hv["nova_services"] = std::move(svcs);
        }
        const std::string cores_s = getf(r, "cores");
        if (!cores_s.empty()) {
            char* endp = nullptr;
            const long c = std::strtol(cores_s.c_str(), &endp, 10);
            if (endp != cores_s.c_str() && *endp == '\0') hv["cores"] = Json::make_int(c);
        }
        const std::pair<const char*, const char*> str_map[] = {
            {"address", "ansible_host"},
            {"user", "ansible_user"},
            {"os", "nova_os"},
            {"arch", "nova_arch"},
            {"public", "nova_public"},
        };
        for (const auto& kv : str_map) {
            const std::string val = getf(r, kv.first);
            if (!val.empty()) hv[kv.second] = Json::make_string(val);
        }
        for (const auto& sf : std::vector<std::pair<const char*, const char*>>{
                 {"runner_scopes", "nova_runner_scopes"}, {"windows_runners", "nova_windows_runners"}}) {
            const std::string v = getf(r, sf.first);
            if (!v.empty()) {
                std::vector<RunnerScope> ws;
                std::string err;
                if (!parse_scopes(v, ws, err)) {
                    return Status::Refused("machine " + m + " has corrupt " + sf.first + " (" + err +
                                           "); run: nova-config machine set " + m + " --" + sf.first + " <value>");
                }
                Json arr = Json::make_array();
                for (const auto& w : ws) arr.arr.push_back(w.to_json());
                hv[sf.second] = std::move(arr);
            }
        }
        const std::string wad = getf(r, "windows_admin_runners");
        if (!wad.empty()) {
            std::vector<AdminRunner> ws;
            std::string err;
            if (!parse_admins(wad, ws, err)) {
                return Status::Refused("machine " + m + " has corrupt windows_admin_runners (" + err +
                                       "); run: nova-config machine set " + m + " --windows_admin_runners <value>");
            }
            for (const auto& a : ws) {
                std::string u = getf(r, "user");
                if (iequals_ascii(a.account, u)) {
                    return Status::Refused("machine " + m + ": admin runner account " + a.account +
                                           " is the machine's user; give the runner its own account; run: nova-config machine set " +
                                           m + " --windows_admin_runners <value>");
                }
            }
            Json arr = Json::make_array();
            for (const auto& w : ws) arr.arr.push_back(w.to_json());
            hv["nova_windows_admin_runners"] = std::move(arr);
        }
        const std::string renv = getf(r, "runner_env");
        if (!renv.empty() && renv != "{}") {
            std::string dummy;
            Status s = mach_kind->find_field("runner_env").canonical(renv, dummy);
            if (!s.ok()) {
                return Status::Refused("machine " + m + " has corrupt runner_env (" + s.msg +
                                       "); run: nova-config machine set " + m + " --runner_env <json-object>");
            }
            Json ej;
            std::string err;
            if (json_parse(renv, ej, err) && ej.kind == JsonKind::Object) {
                Json env_u = Json::make_object();
                for (const auto& kv : ej.obj) {
                    if (kv.second.kind == JsonKind::String) env_u.obj.emplace_back(kv.first, unsafe_json(kv.second.str));
                }
                hv["nova_runner_env"] = std::move(env_u);
            }
        }
        if (m == local_host) hv["ansible_connection"] = Json::make_string("local");
        const std::string os_val = getf(r, "os");
        if (os_val == "darwin") hv["ansible_python_interpreter"] = Json::make_string("/usr/bin/python3");
        if (iequals_ascii(os_val, "windows")) {
            hv["ansible_shell_type"] = Json::make_string("powershell");
            Json hv_j = Json::make_object();
            for (const auto& kv : hv) hv_j.obj.emplace_back(kv.first, kv.second);
            out.hostvars[m] = std::move(hv_j);
            out.windows.push_back(m);
            continue;
        }
        Json hv_j = Json::make_object();
        for (const auto& kv : hv) hv_j.obj.emplace_back(kv.first, kv.second);
        out.hostvars[m] = std::move(hv_j);

        for (const auto& role : split_comma(getf(r, "roles"))) {
            if (role == "bench") out.bench.push_back(m);
            else if (role == "runner") out.runner.push_back(m);
            else if (role == "services") out.services.push_back(m);
        }
        if ((runners > 0 || !getf(r, "runner_scopes").empty()) &&
            std::find(out.runner.begin(), out.runner.end(), m) == out.runner.end()) {
            out.runner.push_back(m);
        }
    }
    return Status::Ok();
}

Status host_hashes(const Inventory& inv, std::map<std::string, std::string>& out) {
    out.clear();
    auto in_group = [](const std::vector<std::string>& g, const std::string& host) {
        return std::find(g.begin(), g.end(), host) != g.end();
    };
    for (const auto& kv : inv.hostvars) {
        const std::string& host = kv.first;
        std::vector<std::string> groups;
        if (in_group(inv.bench, host)) groups.push_back("bench");
        if (in_group(inv.runner, host)) groups.push_back("runner");
        if (in_group(inv.services, host)) groups.push_back("services");
        if (in_group(inv.windows, host)) groups.push_back("windows");
        std::sort(groups.begin(), groups.end());

        Json g_arr = Json::make_array();
        for (const auto& g : groups) g_arr.arr.push_back(Json::make_string(g));
        Json tuple = Json::make_array({Json::make_string(host), kv.second, std::move(g_arr)});
        const std::string data = json_dump(tuple, true, false);
        out[host] = sha256_hex(data);
    }
    return Status::Ok();
}

Json Bill::to_json() const {
    return Json::make_object({
        {"Name", Json::make_string(name)},
        {"Provider", Json::make_string(provider)},
        {"ProviderID", Json::make_string(provider_id)},
        {"Market", Json::make_string(market)},
        {"Price", Json::make_string(price)},
        {"PriceFrom", Json::make_string(price_from)},
        {"Purpose", Json::make_string(purpose)},
        {"ReturnBy", Json::make_string(return_by)},
        {"Hours", Json::make_double(hours)},
        {"Rate", Json::make_double(rate)},
        {"Cost", Json::make_double(cost)},
        {"Known", Json::make_bool(known)},
        {"Past", Json::make_bool(past)},
    });
}

Bill bill_of(const RentedRow& r, Timestamp at) {
    Bill b;
    b.name = r.name;
    b.provider = r.provider;
    b.provider_id = r.provider_id;
    b.market = r.market;
    b.price = r.price;
    b.price_from = r.price_from;
    b.purpose = r.purpose;
    b.return_by = r.return_by;

    Timestamp t;
    const bool tok = parse_rfc3339(r.rented_at, t);
    double p = 0.0;
    bool pok = false;
    if (!r.price.empty()) {
        char* endp = nullptr;
        p = std::strtod(r.price.c_str(), &endp);
        pok = (endp != r.price.c_str() && *endp == '\0');
    }
    if (tok) {
        const double diff_sec = static_cast<double>(at.sec - t.sec) +
                                static_cast<double>(at.nsec - t.nsec) * 1e-9;
        const double hrs = diff_sec / 3600.0;
        b.hours = (hrs > 0.0) ? hrs : 0.0;
    }
    if (pok) b.rate = p;
    b.known = tok && pok;
    if (b.known) b.cost = p * b.hours;
    Timestamp ret;
    if (parse_rfc3339(r.return_by, ret) && ret < at) b.past = true;
    return b;
}

std::string list_rented_json(const std::vector<RentedRow>& rows, Timestamp at) {
    Json bills = Json::make_array();
    int machines = 0, unknown = 0, past = 0;
    double rate = 0.0, cost = 0.0;
    for (const auto& r : rows) {
        const Bill b = bill_of(r, at);
        bills.arr.push_back(b.to_json());
        ++machines;
        rate += b.rate;
        cost += b.cost;
        if (!b.known) ++unknown;
        if (b.past) ++past;
    }
    Json total = Json::make_object({
        {"Machines", Json::make_int(machines)},
        {"Unknown", Json::make_int(unknown)},
        {"Past", Json::make_int(past)},
        {"Rate", Json::make_double(rate)},
        {"Cost", Json::make_double(cost)},
    });
    Json resp = Json::make_object({
        {"machines", std::move(bills)},
        {"total", std::move(total)},
    });
    return json_dump(resp, false, false) + "\n";
}

Status rent_report(LocalStore& st, Timestamp at, std::string& out) {
    std::vector<Row> rows;
    Status s = st.list(*find_kind("rented"), rows);
    if (!s.ok()) return s;
    std::vector<RentedRow> items;
    items.reserve(rows.size());
    for (const auto& row : rows) {
        items.push_back({
            row.name,
            getf(row, "provider"),
            getf(row, "provider_id"),
            getf(row, "market"),
            "",
            "",
            "",
            getf(row, "price"),
            getf(row, "price_from"),
            getf(row, "purpose"),
            "",
            getf(row, "rented_at"),
            getf(row, "return_by"),
        });
    }
    out = list_rented_json(items, at);
    return Status::Ok();
}

}  // namespace nexus::config
