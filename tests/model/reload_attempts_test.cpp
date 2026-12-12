// Unit tests of when the window tries an installed client module (src/client_reload_attempts.h): logic only, no
// clock, no files. The model is models/ReloadRetry.tla; reload_walk binds the code to it.

#include "client_reload_attempts.h"
#include "client_module_checks.h"

#include <cstdio>
#include <string>

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

const std::string kOwn(64, 'a');
const std::string kNew(64, 'b');
const std::string kNewer(64, 'c');

// A try that fails (the install still being written, a load that failed) is made again after 1 s, 2 s and 4 s: four
// tries in all, then the install is left until another comes. A check before the wait ends finds nothing due.
void aFailureIsTriedAgain() {
    ReloadAttempts a(kOwn);
    CHECK(a.due(kNew, 7, 0));
    a.ended(ReloadOutcome::Failed, 0);
    CHECK(a.state() == ReloadState::Retrying && a.retryIn(0) == 1000);
    CHECK(!a.due(kNew, 7, 999));
    CHECK(a.due(kNew, 7, 1000) && a.attempts() == 2);
    a.ended(ReloadOutcome::Failed, 1000);
    CHECK(a.retryIn(1000) == 2000);
    CHECK(a.due(kNew, 7, 3000));
    a.ended(ReloadOutcome::Failed, 3000);
    CHECK(a.retryIn(3000) == 4000);
    CHECK(a.due(kNew, 7, 7000) && a.attempts() == kReloadAttempts);
    a.ended(ReloadOutcome::Failed, 7000);
    CHECK(a.state() == ReloadState::GivenUp && !a.retryIn(7000));
    CHECK(!a.due(kNew, 7, 100000));
    // Another install of the same revision (a new marker) is tried afresh.
    CHECK(a.due(kNew, 8, 100000) && a.attempts() == 1);
    a.ended(ReloadOutcome::Loaded, 100000);
    CHECK(a.state() == ReloadState::Loaded);
}

// One that loaded, or can never load here, is never tried again; a newer install is.
void settledIsNotTriedAgain() {
    ReloadAttempts a(kOwn);
    CHECK(a.due(kNew, 1, 0));
    a.ended(ReloadOutcome::Incompatible, 0);
    CHECK(!a.due(kNew, 1, 60000) && !a.retryIn(60000));
    CHECK(a.due(kNewer, 2, 60000));
    a.ended(ReloadOutcome::Loaded, 60000);
    CHECK(!a.due(kNewer, 2, 120000));
    // A retry waiting is replaced by a newer install, tried at once.
    CHECK(a.due(kNew, 3, 120000));
    a.ended(ReloadOutcome::Failed, 120000);
    CHECK(a.due(kNewer, 4, 120001) && a.attempts() == 1);
}

// The window's own revision is in use from the start, under any marker; nothing is due while a try runs.
void ownRevisionAndOneAtATime() {
    ReloadAttempts a(kOwn);
    CHECK(!a.due(kOwn, 5, 0) && !a.due(kOwn, 6, 0));
    CHECK(a.due(kNew, 7, 0));
    CHECK(!a.due(kNewer, 8, 0));
}

void onlyTheVerifiedCopy() {
    const ModuleFile verified{1, 2, 4096, 100, 7, 101, 3};
    auto other = verified;
    other.inode++;
    auto edited = verified;
    edited.changedNs++;
    const ModuleHash expected{1}, different{2};
    int opened = 0, activated = 0;
    const auto attempt = [&](bool team, bool validation, ModuleFile current, std::optional<ModuleHash> before,
                             std::optional<ModuleHash> mapped) {
        bool loaded = false;
        return attemptModule(team, before,
            [&] { return (!team || validation) && (!loaded || current == verified); },
            [&] { ++opened; loaded = true; return true; },
            [&] { CHECK(loaded); return mapped; },
            [&] { ++activated; return ReloadOutcome::Loaded; });
    };
    CHECK(attempt(true, false, verified, expected, expected) == ReloadOutcome::Failed);
    CHECK(attempt(true, true, verified, {}, expected) == ReloadOutcome::Failed);
    CHECK(opened == 0);
    CHECK(attempt(true, true, other, expected, expected) == ReloadOutcome::Failed);
    CHECK(attempt(true, true, edited, expected, expected) == ReloadOutcome::Failed);
    CHECK(attempt(true, true, verified, expected, different) == ReloadOutcome::Failed);
    CHECK(attempt(true, true, verified, expected, {}) == ReloadOutcome::Failed);
    CHECK(opened == 4 && activated == 0);
    CHECK(attempt(true, true, verified, expected, expected) == ReloadOutcome::Loaded);
    CHECK(attempt(false, false, verified, {}, {}) == ReloadOutcome::Loaded);
    CHECK(activated == 2);
}

void boundedSignature() {
    std::array<std::uint8_t, 64> bytes{
        0xfa, 0xde, 0x0c, 0xc0, 0, 0, 0, 64, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 20,
        0xfa, 0xde, 0x0c, 0x02, 0, 0, 0, 44};
    bytes[56] = 32;
    bytes[57] = 2;
    CHECK(moduleDirectory(bytes).size() == 44);
    CHECK(moduleDirectory(bytes).data() == bytes.data() + 20);
    for (std::size_t i = 0; i < bytes.size(); ++i)
        CHECK(moduleDirectory(std::span(bytes).first(i)).empty());
    bytes[27] = 45;
    CHECK(moduleDirectory(bytes).empty());
    bytes[27] = 44;
    bytes[19] = 65;
    CHECK(moduleDirectory(bytes).empty());
}

}  // namespace

int main() {
    onlyTheVerifiedCopy();
    boundedSignature();
    aFailureIsTriedAgain();
    settledIsNotTriedAgain();
    ownRevisionAndOneAtATime();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("reload attempts: all passed\n");
    return 0;
}
