// The server policy's housekeeping settings (server/housekeeping_posix.h, policy/rules/server/housekeeping.star).

#include "server/housekeeping_posix.h"

#include <cmath>
#include <memory>

#include "pr/json.h"

namespace nexus::housekeeping {

namespace {

PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }

void strings(PrJsonWriter* w, const char* key, const std::vector<std::string>& values) {
    prJsonWriterKey(w, pr(key));
    prJsonWriterBeginArray(w);
    for (const auto& v : values) prJsonWriterString(w, pr(v));
    prJsonWriterEndArray(w);
}

struct Reader {
    PrJson* d;
    std::string* why;

    bool boolean(uint32_t obj, const char* key, bool* out) {
        const auto v = prJsonMember(d, obj, pr(key));
        if (v == kPrJsonMissing) return true;
        const auto k = prJsonKind(d, v);
        if (k != PrJsonKind_True && k != PrJsonKind_False) {
            *why = std::string("housekeeping's ") + key + " must be true or false";
            return false;
        }
        *out = k == PrJsonKind_True;
        return true;
    }
    // A number of `unit`s, from 0 to `max`, stored as a whole number.
    bool number(uint32_t obj, const char* key, double unit, double max, std::int64_t* out) {
        const auto v = prJsonMember(d, obj, pr(key));
        if (v == kPrJsonMissing) return true;
        const double n = prJsonNumber(d, v, -1);
        if (prJsonKind(d, v) != PrJsonKind_Number || !(n >= 0) || n > max) {
            *why = std::string("housekeeping's ") + key + " must be a number from 0 to " +
                std::to_string(static_cast<long long>(max));
            return false;
        }
        *out = static_cast<std::int64_t>(std::llround(n * unit));
        return true;
    }
    bool list(uint32_t obj, const char* key, std::vector<std::string>* out) {
        const auto v = prJsonMember(d, obj, pr(key));
        if (v == kPrJsonMissing) return true;
        if (prJsonKind(d, v) != PrJsonKind_Array) {
            *why = std::string("housekeeping's ") + key + " must be a list of strings";
            return false;
        }
        out->clear();
        for (uint32_t i = 0; i < prJsonCount(d, v); ++i) {
            const auto item = prJsonElement(d, v, i);
            if (prJsonKind(d, item) != PrJsonKind_String) {
                *why = std::string("housekeeping's ") + key + " must hold strings only";
                return false;
            }
            const auto s = prJsonString(d, item);
            out->emplace_back(s.data, s.size);
        }
        return true;
    }
};

} // namespace

std::string policyContext(const PolicyContext& context) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("home"));
    prJsonWriterString(w.get(), pr(context.home));
    strings(w.get(), "ai_dirs", context.aiDirs);
    strings(w.get(), "temp", context.temp);
    prJsonWriterEndObject(w.get());
    const auto text = prJsonWriterText(w.get());
    return std::string(text.data, text.size);
}

bool fromPolicy(const std::string& answer, const std::string& home, Settings* out, std::string* why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    PrJson* d = doc.get();
    if (!prJsonParse(d, pr(answer), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object) {
        *why = "housekeeping must return an object of settings (policy/rules/server/housekeeping.star)";
        return false;
    }
    Settings s;
    s.home = home;
    Reader r{d, why};
    constexpr double kHour = 3600, kMinute = 60, kDay = 86400, kGiBd = static_cast<double>(kGiB);
    std::int64_t percent = s.lowFreePercent;
    if (!r.boolean(0, "enabled", &s.enabled) || !r.boolean(0, "dry_run", &s.dryRun) ||
        !r.number(0, "every_hours", kHour, 24 * 30, &s.everySeconds) ||
        !r.number(0, "first_minutes", kMinute, 24 * 60, &s.firstSeconds) ||
        !r.number(0, "pressure_check_minutes", kMinute, 24 * 60, &s.pressureCheckSeconds) ||
        !r.number(0, "pressure_repeat_minutes", kMinute, 24 * 60, &s.pressureRepeatSeconds) ||
        !r.number(0, "low_free_percent", 1, 100, &percent) ||
        !r.number(0, "low_free_gib", kGiBd, 1 << 20, &s.lowFreeBytes) ||
        !r.number(0, "quiet_hours", kHour, 24 * 365, &s.quietSeconds) ||
        !r.number(0, "clone_quiet_days", kDay, 3650, &s.cloneQuietSeconds) ||
        !r.number(0, "cache_max_gib", kGiBd, 1 << 20, &s.cacheMaxBytes) ||
        !r.number(0, "job_keep_hours", kHour, 24 * 365, &s.jobKeepSeconds) ||
        !r.list(0, "roots", &s.roots) || !r.list(0, "host_roots", &s.hostRoots) || !r.list(0, "temps", &s.temps) ||
        !r.list(0, "keep", &s.keep) ||
        !r.list(0, "temp_prefixes", &s.tempPrefixes))
        return false;
    if (!s.hostRoots.empty()) {
        *why = std::string(kHostRootsRefused);
        return false;
    }
    s.lowFreePercent = static_cast<int>(percent);
    // A timer of 0 would run without end: the shortest is a minute.
    if (s.everySeconds < 60) s.everySeconds = 60;
    if (s.pressureCheckSeconds < 60) s.pressureCheckSeconds = 60;
    const auto remove = prJsonMember(d, 0, pr("remove"));
    if (remove != kPrJsonMissing) {
        if (prJsonKind(d, remove) != PrJsonKind_Object) {
            *why = "housekeeping's remove must be an object of true or false by class";
            return false;
        }
        if (!r.boolean(remove, "build", &s.build) || !r.boolean(remove, "node_modules", &s.nodeModules) ||
            !r.boolean(remove, "cache", &s.cache) || !r.boolean(remove, "temp", &s.temp) ||
            !r.boolean(remove, "tlc", &s.tlc) || !r.boolean(remove, "spill", &s.spill) ||
            !r.boolean(remove, "jobs", &s.jobs) ||
            !r.boolean(remove, "clones", &s.clones))
            return false;
    }
    const auto jobs = prJsonMember(d, 0, pr("jobs"));
    if (jobs != kPrJsonMissing) {
        if (prJsonKind(d, jobs) != PrJsonKind_String) {
            *why = "housekeeping's jobs must be a directory";
            return false;
        }
        const auto j = prJsonString(d, jobs);
        s.jobsDir.assign(j.data, j.size);
    }
    *out = s;
    return true;
}

} // namespace nexus::housekeeping
