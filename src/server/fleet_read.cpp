// The fleet as nexus-server reads it (server/fleet_read.h): the inventory's and the tailnet's texts made into lists,
// and the two policy calls that decide over them.

#include "server/fleet_read.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>
#include <type_traits>

#include "pr/json.h"

namespace nexus::server {

namespace {

using Doc = std::unique_ptr<PrJson, decltype(&prJsonDestroy)>;
using Writer = std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)>;
using Index = std::remove_const_t<decltype(kPrJsonMissing)>;

PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }

Doc parse(const std::string& text) {
    Doc d(prJsonCreate(), prJsonDestroy);
    if (!prJsonParse(d.get(), pr(text), nullptr) || prJsonKind(d.get(), 0) != PrJsonKind_Object) d.reset();
    return d;
}

std::string stringAt(PrJson* d, Index i) {
    const auto s = prJsonString(d, i);
    return std::string(s.data, s.size);
}

// A field as text: a string as it is, a whole number in digits, anything else empty.
std::string textOf(PrJson* d, Index obj, const char* key) {
    const auto i = prJsonMember(d, obj, pr(key));
    if (i == kPrJsonMissing) return {};
    if (prJsonKind(d, i) == PrJsonKind_String) return stringAt(d, i);
    if (prJsonKind(d, i) == PrJsonKind_Number) {
        const double n = prJsonNumber(d, i, 0);
        if (n == std::floor(n) && std::fabs(n) < 1e15) return std::to_string(static_cast<long long>(n));
    }
    return {};
}

int intOf(PrJson* d, Index obj, const char* key) {
    const auto i = prJsonMember(d, obj, pr(key));
    if (i != kPrJsonMissing && prJsonKind(d, i) == PrJsonKind_Number) {
        const double n = prJsonNumber(d, i, 0);
        if (std::isfinite(n) && n >= 0 && n <= 1000000 && n == std::floor(n)) return static_cast<int>(n);
        return 0;
    }
    const auto s = textOf(d, obj, key);
    int n = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return 0;
        n = n * 10 + (c - '0');
        if (n > 1000000) return 0;
    }
    return n;
}

// A list of strings: a JSON array of strings, or one comma-separated string.
std::vector<std::string> listOf(PrJson* d, Index obj, const char* key) {
    std::vector<std::string> out;
    const auto i = prJsonMember(d, obj, pr(key));
    if (i == kPrJsonMissing) return out;
    if (prJsonKind(d, i) == PrJsonKind_Array) {
        for (uint32_t k = 0; k < prJsonCount(d, i); ++k) {
            const auto e = prJsonElement(d, i, k);
            if (prJsonKind(d, e) == PrJsonKind_String) out.push_back(stringAt(d, e));
        }
        return out;
    }
    if (prJsonKind(d, i) != PrJsonKind_String) return out;
    const auto s = stringAt(d, i);
    std::size_t start = 0;
    while (start <= s.size()) {
        const auto comma = s.find(',', start);
        const auto part = s.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!part.empty()) out.push_back(part);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

// Each item's fields object of nova-config's {"items":[{"fields":{...}}]}, every one with a string name; or false.
bool itemFields(PrJson* d, std::vector<Index>& out) {
    const auto items = prJsonMember(d, 0, pr("items"));
    if (items == kPrJsonMissing || prJsonKind(d, items) != PrJsonKind_Array) return false;
    for (uint32_t k = 0; k < prJsonCount(d, items); ++k) {
        const auto fields = prJsonMember(d, prJsonElement(d, items, k), pr("fields"));
        if (fields == kPrJsonMissing || prJsonKind(d, fields) != PrJsonKind_Object) return false;
        const auto name = prJsonMember(d, fields, pr("name"));
        if (name == kPrJsonMissing || prJsonKind(d, name) != PrJsonKind_String || prJsonString(d, name).size == 0)
            return false;
        out.push_back(fields);
    }
    return true;
}

std::string cut(const std::string& s, std::size_t n) {
    if (s.size() <= n) return s;
    auto out = s.substr(0, n);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80)) out.pop_back();
    return out;
}

TailnetNode node(PrJson* d, Index n, bool self) {
    TailnetNode t;
    t.hostName = textOf(d, n, "HostName");
    t.dnsName = textOf(d, n, "DNSName");
    while (!t.dnsName.empty() && t.dnsName.back() == '.') t.dnsName.pop_back();
    t.name = t.dnsName.empty() ? t.hostName : t.dnsName.substr(0, t.dnsName.find('.'));
    for (auto& c : t.name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    t.addresses = listOf(d, n, "TailscaleIPs");
    t.os = textOf(d, n, "OS");
    t.lastSeen = textOf(d, n, "LastSeen");
    if (t.lastSeen.rfind("0001-01-01", 0) == 0) t.lastSeen.clear();
    t.tags = listOf(d, n, "Tags");
    const auto online = prJsonMember(d, n, pr("Online"));
    t.online = self || (online != kPrJsonMissing && prJsonKind(d, online) == PrJsonKind_True);
    t.self = self;
    return t;
}

void key(PrJsonWriter* w, const char* k) { prJsonWriterKey(w, pr(k)); }
void str(PrJsonWriter* w, const char* k, const std::string& v) {
    key(w, k);
    prJsonWriterString(w, pr(v));
}
void num(PrJsonWriter* w, const char* k, int v) {
    key(w, k);
    prJsonWriterNumber(w, v);
}
void flag(PrJsonWriter* w, const char* k, bool v) {
    key(w, k);
    prJsonWriterBool(w, v);
}
void strs(PrJsonWriter* w, const char* k, const std::vector<std::string>& v) {
    key(w, k);
    prJsonWriterBeginArray(w);
    for (const auto& s : v) prJsonWriterString(w, pr(s));
    prJsonWriterEndArray(w);
}

std::string call(policy::Host& host, const std::string& path, const char* event, const std::string& context,
    Doc& doc, std::string& why) {
    const auto answer = host.decide(path, event, context, why);
    if (!why.empty()) return {};
    doc = parse(answer);
    if (!doc) {
        why = std::string(event) + " must return an object";
        return {};
    }
    const auto refused = prJsonMember(doc.get(), 0, pr("refused"));
    if (refused != kPrJsonMissing) {
        why = prJsonKind(doc.get(), refused) == PrJsonKind_String ? stringAt(doc.get(), refused)
                                                                   : std::string(event) + " refused";
        if (why.empty()) why = std::string(event) + " refused";
    }
    return answer;
}

// The policy's context: the fleet, with `extra` members written first.
template <typename Extra>
std::string context(const std::vector<FleetMachine>& machines, const std::vector<TailnetNode>& tailnet,
    const std::vector<RentedMachine>& rented, Extra extra) {
    Writer w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    extra(w.get());
    key(w.get(), "machines");
    prJsonWriterBeginArray(w.get());
    for (const auto& m : machines) {
        prJsonWriterBeginObject(w.get());
        str(w.get(), "name", m.name);
        str(w.get(), "address", m.address);
        str(w.get(), "user", m.user);
        str(w.get(), "os", m.os);
        str(w.get(), "arch", m.arch);
        num(w.get(), "cores", m.cores);
        strs(w.get(), "roles", m.roles);
        num(w.get(), "runners", m.runners);
        str(w.get(), "note", m.note);
        prJsonWriterEndObject(w.get());
    }
    prJsonWriterEndArray(w.get());
    key(w.get(), "tailnet");
    prJsonWriterBeginArray(w.get());
    for (const auto& t : tailnet) {
        prJsonWriterBeginObject(w.get());
        str(w.get(), "name", t.name);
        str(w.get(), "host_name", t.hostName);
        str(w.get(), "dns_name", t.dnsName);
        strs(w.get(), "addresses", t.addresses);
        str(w.get(), "os", t.os);
        str(w.get(), "last_seen", t.lastSeen);
        strs(w.get(), "tags", t.tags);
        flag(w.get(), "online", t.online);
        flag(w.get(), "self", t.self);
        prJsonWriterEndObject(w.get());
    }
    prJsonWriterEndArray(w.get());
    key(w.get(), "rented");
    prJsonWriterBeginArray(w.get());
    for (const auto& r : rented) {
        prJsonWriterBeginObject(w.get());
        str(w.get(), "name", r.name);
        str(w.get(), "provider", r.provider);
        str(w.get(), "address", r.address);
        str(w.get(), "user", r.user);
        str(w.get(), "price", r.price);
        str(w.get(), "purpose", r.purpose);
        str(w.get(), "rented_by", r.rentedBy);
        str(w.get(), "rented_at", r.rentedAt);
        str(w.get(), "return_by", r.returnBy);
        prJsonWriterEndObject(w.get());
    }
    prJsonWriterEndArray(w.get());
    prJsonWriterEndObject(w.get());
    const auto text = prJsonWriterText(w.get());
    return std::string(text.data, text.size);
}

} // namespace

bool parseMachines(const std::string& text, std::vector<FleetMachine>& out, std::string& why) {
    out.clear();
    auto doc = parse(text);
    std::vector<Index> items;
    if (!doc || !itemFields(doc.get(), items)) {
        why = "The fleet's inventory could not be read: " + cut(text, 200);
        return false;
    }
    auto* d = doc.get();
    for (const auto f : items)
        out.push_back({textOf(d, f, "name"), textOf(d, f, "address"), textOf(d, f, "user"), textOf(d, f, "os"),
            textOf(d, f, "arch"), textOf(d, f, "note"), intOf(d, f, "cores"), intOf(d, f, "runners"),
            listOf(d, f, "roles")});
    return true;
}

bool parseRented(const std::string& text, std::vector<RentedMachine>& out, std::string& why) {
    out.clear();
    auto doc = parse(text);
    std::vector<Index> items;
    if (!doc || !itemFields(doc.get(), items)) {
        why = "The fleet's rented machines could not be read: " + cut(text, 200);
        return false;
    }
    auto* d = doc.get();
    for (const auto f : items)
        out.push_back({textOf(d, f, "name"), textOf(d, f, "provider"), textOf(d, f, "address"), textOf(d, f, "user"),
            textOf(d, f, "price"), textOf(d, f, "purpose"), textOf(d, f, "rented_by"), textOf(d, f, "rented_at"),
            textOf(d, f, "return_by")});
    return true;
}

bool parseTailnet(const std::string& text, std::vector<TailnetNode>& out, std::string& why) {
    out.clear();
    auto doc = parse(text);
    auto* d = doc.get();
    const auto self = d ? prJsonMember(d, 0, pr("Self")) : kPrJsonMissing;
    if (!d || self == kPrJsonMissing || prJsonKind(d, self) != PrJsonKind_Object) {
        why = "The tailnet's status could not be read: " + cut(text, 200);
        return false;
    }
    out.push_back(node(d, self, true));
    const auto peers = prJsonMember(d, 0, pr("Peer"));
    if (peers != kPrJsonMissing && prJsonKind(d, peers) == PrJsonKind_Object) {
        // The object's members are its keys, each followed by its value through prJsonMember.
        for (auto i = prJsonFirst(d, peers); i != kPrJsonMissing; i = prJsonAfter(d, peers, i)) {
            const auto value = prJsonMember(d, peers, pr(stringAt(d, i)));
            if (value != kPrJsonMissing && prJsonKind(d, value) == PrJsonKind_Object) out.push_back(node(d, value, false));
        }
    } else if (peers != kPrJsonMissing && prJsonKind(d, peers) != PrJsonKind_Null) {
        why = "The tailnet's status could not be read: Peer is not an object";
        out.clear();
        return false;
    }
    for (const auto& n : out)
        if (n.name.empty()) {
            why = "The tailnet's status could not be read: a node has no name";
            out.clear();
            return false;
        }
    return true;
}

std::string fleetContext(const std::vector<FleetMachine>& machines, const std::vector<TailnetNode>& tailnet,
    const std::vector<RentedMachine>& rented) {
    return context(machines, tailnet, rented, [](PrJsonWriter*) {});
}

bool policySshTarget(policy::Host& host, const std::string& path, const std::string& name,
    const std::vector<FleetMachine>& machines, const std::vector<TailnetNode>& tailnet, SshTarget& out,
    std::string& why) {
    out = {};
    why.clear();
    const auto ctx = context(machines, tailnet, {}, [&](PrJsonWriter* w) { str(w, "host", name); });
    Doc doc(nullptr, prJsonDestroy);
    call(host, path, "ssh_target", ctx, doc, why);
    if (!why.empty()) return false;
    auto* d = doc.get();
    out = {name, textOf(d, 0, "address"), textOf(d, 0, "user"), textOf(d, 0, "host_key_alias")};
    why = checkSshTarget(out);
    if (!why.empty()) {
        why = "The server policy's ssh_target for " + name + " cannot be used: " + why;
        out = {};
        return false;
    }
    return true;
}

bool policyFleetView(policy::Host& host, const std::string& path, const std::string& verb, const std::string& name,
    const std::vector<FleetMachine>& machines, const std::vector<TailnetNode>& tailnet,
    const std::vector<RentedMachine>& rented, std::string& text, std::string& why) {
    text.clear();
    why.clear();
    const auto ctx = context(machines, tailnet, rented, [&](PrJsonWriter* w) {
        str(w, "verb", verb);
        str(w, "name", name);
    });
    Doc doc(nullptr, prJsonDestroy);
    call(host, path, "fleet", ctx, doc, why);
    if (!why.empty()) return false;
    const auto t = prJsonMember(doc.get(), 0, pr("text"));
    if (t == kPrJsonMissing || prJsonKind(doc.get(), t) != PrJsonKind_String) {
        why = "fleet must return {text} or {refused}";
        return false;
    }
    text = stringAt(doc.get(), t);
    return true;
}

} // namespace nexus::server
