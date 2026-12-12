#include "server/template_source.h"

#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <random>

#include "pr/json.h"

namespace nexus::server {
namespace {

constexpr auto fileName = "/client-template.json";
// Keep a replacement out of the interval between reading a snapshot and confirming its name.
std::mutex promotions;

std::string encode(const ClientTemplate& next) {
    const auto config = templateConfig(next.leaves);
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> d(prJsonCreate(), prJsonDestroy);
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> writer(prJsonWriterCreate(), prJsonWriterDestroy);
    auto* w = writer.get();
    if (!d || !w || !prJsonParse(d.get(), {config.data(), config.size()}, nullptr)) return {};
    prJsonWriterBeginObject(w);
    prJsonWriterKey(w, {"version", 7});
    prJsonWriterNumber(w, 1);
    prJsonWriterKey(w, {"origin", 6});
    prJsonWriterString(w, {next.origin.data(), next.origin.size()});
    prJsonWriterKey(w, {"revision", 8});
    prJsonWriterNumber(w, static_cast<double>(next.revision));
    prJsonWriterKey(w, {"settings", 8});
    prJsonWriterValue(w, d.get(), prJsonMember(d.get(), 0, {"settings", 8}));
    prJsonWriterKey(w, {"revisions", 9});
    prJsonWriterBeginObject(w);
    for (const auto& [key, rev] : next.revisions) {
        prJsonWriterKey(w, {key.data(), key.size()});
        prJsonWriterNumber(w, static_cast<double>(rev));
    }
    prJsonWriterEndObject(w);
    prJsonWriterEndObject(w);
    const auto bytes = prJsonWriterText(w);
    return std::string(bytes.data, bytes.size);
}

bool readTemplate(store::Fs& fs, const std::string& dir, std::string& bytes, ClientTemplate& state, std::string& why) {
    why.clear();
    bytes.clear();
    store::Bytes data;
    const auto result = fs.read(dir + fileName, 0, kMaxTemplateBytes + 1, data);
    if (result.code() == store::Status::Code::NotFound) return true;
    if (!result.is_ok()) {
        why = result.message();
        return false;
    }
    std::string candidate(data.begin(), data.end());
    if (!parseTemplate(candidate, state, why)) return false;
    bytes.swap(candidate);
    return true;
}

std::string publicationId() {
    std::random_device random;
    char id[33];
    std::snprintf(id, sizeof id, "%08x%08x%08x%08x", random(), random(), random(), random());
    return id;
}

} // namespace

bool getTemplate(store::Fs& fs, const std::string& dir, std::string& bytes, std::string& why) {
    ClientTemplate state;
    if (!readTemplate(fs, dir, bytes, state, why)) return false;
    if (bytes.empty()) return true;
    // A publisher may have exited just after rename, or its directory sync may have failed.
    // The OS still shows the new revision in either case. A peer must never remember it
    // until the name is durable, or a later rollback could reuse the same revision number.
    const auto status = fs.sync_dir(dir);
    if (status.is_ok()) return true;
    bytes.clear();
    why = status.message();
    return false;
}

bool getTemplate(const std::string& dir, std::string& bytes, std::string& why) {
    std::lock_guard guard(promotions);
    return getTemplate(*store::make_posix_fs(), dir, bytes, why);
}

bool setTemplate(store::Fs& fs, const std::string& dir, const std::string& configJSON,
                 const std::string& nonce, std::string& stamp, std::string& why) {
    stamp.clear();
    ClientTemplate next;
    std::string candidate;
    if (!readTemplate(fs, dir, candidate, next, why)) return false;
    std::map<std::string, std::string> incoming;
    if (!templateLeaves(configJSON, incoming, why)) return false;
    if (candidate.empty() || incoming != next.leaves) {
        if (next.revision >= 9007199254740991ULL) {
            why = "The template revision counter is full.";
            return false;
        }
        if (next.origin.empty()) next.origin = nonce;
        ++next.revision;
        // Keep deletions, even after later unrelated edits. A returning client may have missed many promotions.
        for (const auto& [key, value] : next.leaves)
            if (!incoming.count(key)) next.revisions[key] = next.revision;
        for (const auto& [key, value] : incoming) {
            const auto old = next.leaves.find(key);
            if (old == next.leaves.end() || old->second != value) next.revisions[key] = next.revision;
        }
        next.leaves.swap(incoming);
        candidate = encode(next);
        if (candidate.empty() || candidate.size() > kMaxTemplateBytes) {
            why = "The template and its revision history must fit in 64 KiB.";
            return false;
        }

        const auto tmp = dir + fileName + ".tmp-" + nonce;
        const store::Bytes bytes(candidate.begin(), candidate.end());
        auto status = fs.write_new(tmp, bytes);
        if (!status.is_ok()) {
            // The create may have failed because this name was taken.
            why = status.message();
            return false;
        }
        status = fs.rename(tmp, dir + fileName);
        if (!status.is_ok()) {
            (void)fs.remove(tmp);
            why = status.message();
            return false;
        }
    }
    // A retry after an interrupted rename may already see this version. Flush the directory even in that case.
    const auto status = fs.sync_dir(dir);
    if (!status.is_ok()) {
        why = status.message();
        return false;
    }
    stamp.swap(candidate);
    return true;
}

bool setTemplate(const std::string& dir, const std::string& configJSON, std::string& stamp, std::string& why) {
    std::lock_guard guard(promotions);
    std::string nonce;
    try {
        nonce = publicationId();
    } catch (const std::exception&) {
        stamp.clear();
        why = "Could not allocate a template publication ID.";
        return false;
    }
    return setTemplate(*store::make_posix_fs(), dir, configJSON, nonce, stamp, why);
}

} // namespace nexus::server
