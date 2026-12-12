#include "client_template.h"

#include <charconv>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>

#include "client_config.h"
#include "client_template_plan.h"
#include "pr/json.h"

namespace nexus {
namespace {

// The desktop already holds claimClientHome. Serialize a receipt from promotion
// and one from the bundle worker in this window.
// The config writer separately compares the exported settings under its edit lock.
std::mutex receipts;

std::string receiptPath(const std::string& home, const server::ClientTemplate& offer) {
    // parseTemplate has already checked that origin contains exactly 32 hex digits.
    return home + "/client-template-" + offer.origin + ".revision";
}

bool readReceipt(const std::string& path, std::uint64_t& revision, std::string& why) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !ec) {
        revision = 0;
        return true;
    }
    std::ifstream in(path, std::ios::binary);
    char buf[21];
    in.read(buf, sizeof buf);
    const auto n = in.gcount();
    const auto parsed = std::from_chars(buf, buf + n, revision);
    if (!in.eof() || in.bad() || parsed.ec != std::errc{} || parsed.ptr != buf + n || revision == 0) {
        why = "could not read the template receipt";
        return false;
    }
    return true;
}

bool writeReceipt(const std::string& path, std::uint64_t revision, std::string& why) {
    const auto tmp = path + ".new";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << std::to_string(revision);
    out.close();
    std::error_code ec;
    if (out) {
        std::filesystem::rename(tmp, path, ec);
        if (!ec) return true;
    }
    std::filesystem::remove(tmp, ec);
    why = "could not save the template receipt";
    return false;
}

bool answer(const std::string& json, std::string* config, std::string& why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!doc || !prJsonParse(doc.get(), {json.data(), json.size()}, nullptr)) {
        why = "no readable answer from client config";
        return false;
    }
    if (prJsonKind(doc.get(), prJsonMember(doc.get(), 0, {"ok", 2})) != PrJsonKind_True) {
        const auto reason = prJsonMember(doc.get(), 0, {"why", 3});
        why = "client config refused the template";
        if (prJsonKind(doc.get(), reason) == PrJsonKind_String) {
            const auto message = prJsonString(doc.get(), reason);
            why.assign(message.data, message.size);
        }
        return false;
    }
    if (!config && prJsonKind(doc.get(), prJsonMember(doc.get(), 0, {"warning", 7})) == PrJsonKind_String) {
        // The layer was saved. Retrying won't recreate the missing undo record.
        std::fprintf(stderr, "nexus: client template applied but history was not saved. Undo may be unavailable.\n");
    }
    if (config) {
        const auto value = prJsonMember(doc.get(), 0, {"config", 6});
        std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> writer(prJsonWriterCreate(), prJsonWriterDestroy);
        if (!writer || prJsonKind(doc.get(), value) != PrJsonKind_Object) {
            why = "no settings in the client config export";
            return false;
        }
        prJsonWriterValue(writer.get(), doc.get(), value);
        const auto text = prJsonWriterText(writer.get());
        if (!text.size) {
            why = "could not read the exported settings";
            return false;
        }
        config->assign(text.data, text.size);
    }
    return true;
}

std::string utcNow() {
    const auto now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &now) != 0) return {};
#else
    if (!gmtime_r(&now, &utc)) return {};
#endif
    char text[24];
    if (!std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &utc)) return {};
    return text;
}

bool reconcile(const std::string& home, const std::string& bytes, bool source, std::string& why) {
    if (home.empty()) {
        why = "the window has no client directory";
        return false;
    }
    server::ClientTemplate offer;
    if (!server::parseTemplate(bytes, offer, why)) return false;
    const auto path = receiptPath(home, offer);
    std::lock_guard<std::mutex> guard(receipts);
    std::uint64_t seen = 0;
    if (!readReceipt(path, seen, why)) return false;
    if (offer.revision <= seen) return true;
    if (!source) {
        std::string before;
        ClientSettings local;
        if (!answer(clientConfigCall(home, R"({"verb":"export"})"), &before, why) ||
            !server::localConfigLeaves(before, local, why)) return false;
        const auto merged = withTemplate(local, offer, seen);
        if (merged != local) {
            const auto after = server::templateConfig(merged);
            if (after.empty()) {
                why = "a local setting conflicts with the template's object layout";
                return false;
            }
            const auto time = utcNow();
            if (time.empty()) {
                why = "cannot date the template update";
                return false;
            }
            const auto request = R"({"verb":"apply","who":"client template","ai":"","time":")" + time +
                R"(","expected":)" + before + R"(,"config":)" + after + "}";
            if (!answer(clientConfigCall(home, request), nullptr, why)) return false;
        }
    }
    // Never acknowledge before the apply. A failed receipt write leaves this revision
    // pending. A retry against the same settings skips a duplicate history entry.
    return writeReceipt(path, offer.revision, why);
}
} // namespace

bool takeClientTemplate(const std::string& home, const std::string& bytes, std::string& why) {
    return reconcile(home, bytes, false, why);
}

bool rememberTemplate(const std::string& home, const std::string& stamp, std::string& why) {
    return reconcile(home, stamp, true, why);
}

} // namespace nexus
