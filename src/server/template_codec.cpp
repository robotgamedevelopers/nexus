#include "server/client_template.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <set>
#include <utility>

#include "pr/json.h"

namespace nexus::server {
namespace {

using Json = std::unique_ptr<PrJson, decltype(&prJsonDestroy)>;
using Writer = std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)>;
using Leaves = std::map<std::string, std::string>;

std::string text(PrStringView v) {
    return v.size ? std::string(v.data, v.size) : std::string{};
}

bool validPath(const std::string& key) {
    return !key.empty() && key.front() != '.' && key.back() != '.' && key.find("..") == key.npos &&
           key.find('\0') == key.npos && std::count(key.begin(), key.end(), '.') < 8;
}

// Prax represents a JSON number by a double. Keep every revision exactly representable.
bool revision(PrJson* d, PrJsonValueIndex i, std::uint64_t& out) {
    if (prJsonKind(d, i) != PrJsonKind_Number) return false;
    const double n = prJsonNumber(d, i, 0);
    if (!(n >= 1 && n <= 9007199254740991.0 && n == std::floor(n))) return false;
    out = static_cast<std::uint64_t>(n);
    return true;
}

bool flatten(PrJson* d, PrJsonValueIndex object, const std::string& prefix, Leaves& leaves) {
    if (prJsonKind(d, object) != PrJsonKind_Object) return false;
    std::set<std::string> keys;
    for (auto k = prJsonFirst(d, object); k != kPrJsonMissing; k = prJsonAfter(d, object, k)) {
        const auto name = text(prJsonString(d, k));
        if (name.find('.') != name.npos || !keys.insert(name).second) return false;
        const auto path = prefix + name;
        if (!validPath(path)) return false;
        const auto value = k + 1;
        if (prJsonKind(d, value) == PrJsonKind_Object && prJsonCount(d, value)) {
            if (!flatten(d, value, path + ".", leaves)) return false;
        } else {
            Writer w(prJsonWriterCreate(), prJsonWriterDestroy);
            if (!w) return false;
            prJsonWriterValue(w.get(), d, value);
            leaves.emplace(path, text(prJsonWriterText(w.get())));
        }
    }
    return true;
}

bool decode(const std::string& bytes, ClientTemplate& out, bool published) {
    if (published && bytes.size() > kMaxTemplateBytes) return false;
    Json json(prJsonCreate(), prJsonDestroy);
    auto* d = json.get();
    if (!d || !prJsonParse(d, {bytes.data(), bytes.size()}, nullptr) ||
        prJsonKind(d, 0) != PrJsonKind_Object || prJsonCount(d, 0) != (published ? 5u : 2u)) return false;
    std::uint64_t version = 0;
    if (!revision(d, prJsonMember(d, 0, {"version", 7}), version) || version != 1 ||
        !flatten(d, prJsonMember(d, 0, {"settings", 8}), {}, out.leaves)) return false;
    if (!published) return true;
    out.origin = text(prJsonString(d, prJsonMember(d, 0, {"origin", 6})));
    if (out.origin.size() != 32 || out.origin.find_first_not_of("0123456789abcdef") != out.origin.npos ||
        !revision(d, prJsonMember(d, 0, {"revision", 8}), out.revision)) return false;
    const auto revisions = prJsonMember(d, 0, {"revisions", 9});
    if (prJsonKind(d, revisions) != PrJsonKind_Object) return false;
    for (auto k = prJsonFirst(d, revisions); k != kPrJsonMissing; k = prJsonAfter(d, revisions, k)) {
        const auto path = text(prJsonString(d, k));
        std::uint64_t n = 0;
        if (!validPath(path) || !revision(d, k + 1, n) || n > out.revision ||
            !out.revisions.emplace(path, n).second) return false;
    }
    for (const auto& leaf : out.leaves)
        if (!out.revisions.count(leaf.first)) return false;
    return true;
}

// Rebuild the settings tree, rejecting a path that would shadow another setting.
struct Tree {
    std::map<std::string, Tree> children;
    const std::string* value = nullptr;

    bool insert(const std::string& path, const std::string& json) {
        if (!validPath(path)) return false;
        Tree* node = this;
        std::size_t from = 0;
        for (;;) {
            if (node->value) return false;
            const auto dot = path.find('.', from);
            node = &node->children[path.substr(from, dot - from)];
            if (dot == path.npos) break;
            from = dot + 1;
        }
        if (!node->children.empty()) return false;
        node->value = &json;
        return true;
    }

    bool write(PrJsonWriter* w, PrJson* d) const {
        if (value) {
            if (!prJsonParse(d, {value->data(), value->size()}, nullptr)) return false;
            prJsonWriterValue(w, d, 0);
        } else {
            prJsonWriterBeginObject(w);
            for (const auto& [key, node] : children) {
                prJsonWriterKey(w, {key.data(), key.size()});
                if (!node.write(w, d)) return false;
            }
            prJsonWriterEndObject(w);
        }
        return true;
    }
};

} // namespace

bool parseTemplate(const std::string& bytes, ClientTemplate& out, std::string& why) {
    ClientTemplate candidate;
    if (!decode(bytes, candidate, true)) {
        why = "Invalid client template or unsupported template version.";
        return false;
    }
    out = std::move(candidate);
    why.clear();
    return true;
}

bool templateLeaves(const std::string& configJSON, Leaves& leaves, std::string& why) {
    ClientTemplate candidate;
    if (configJSON.size() > kMaxTemplateBytes || !decode(configJSON, candidate, false)) {
        why = "Expected version 1 client settings with unambiguous paths within 64 KiB.";
        return false;
    }
    leaves = std::move(candidate.leaves);
    why.clear();
    return true;
}

bool localConfigLeaves(const std::string& configJSON, Leaves& leaves, std::string& why) {
    constexpr std::size_t limit = 2 * 1024 * 1024; // policy/native/src/lib.rs LIMIT
    ClientTemplate candidate;
    if (configJSON.size() > limit || !decode(configJSON, candidate, false)) {
        why = "Expected version 1 local settings with unambiguous paths within 2 MiB.";
        return false;
    }
    leaves = std::move(candidate.leaves);
    why.clear();
    return true;
}

std::string templateConfig(const Leaves& leaves) {
    Tree root;
    for (const auto& [path, json] : leaves)
        if (!root.insert(path, json)) return {};
    Writer writer(prJsonWriterCreate(), prJsonWriterDestroy);
    Json d(prJsonCreate(), prJsonDestroy);
    auto* w = writer.get();
    if (!w || !d) return {};
    prJsonWriterBeginObject(w);
    prJsonWriterKey(w, {"version", 7});
    prJsonWriterNumber(w, 1);
    prJsonWriterKey(w, {"settings", 8});
    if (!root.write(w, d.get())) return {};
    prJsonWriterEndObject(w);
    return text(prJsonWriterText(w));
}

} // namespace nexus::server
