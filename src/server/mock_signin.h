// The Mock provider's sign-in helper (docs/setup.md, "Testing without an AI account"): `nexus server mock-signin
// --account NAME [--auto]`, the drivers file's `signin mock` command, which the server's sign-in runner starts like any
// provider's enrollment helper (server/signin_runner.h). It stands in for a vendor's login and touches nothing real:
//
// - it serves a private page on the server's loopback, http://127.0.0.1:<port>/nexus-signin/<64 hex>, the shape every
//   local-page sign-in has (sync/signin.h usesLocalSignInPage);
// - it hands the URL over by running `open <url>`, which on the runner's PATH is nexus-signin-open (the same browser
//   hand-off as every other sign-in), and the window holding the flow opens the page;
// - the page has one button, "Sign in", focused, so one click or Enter signs in; with --auto the first fetch of the
//   page signs in, or, when nothing fetches it within kAutoMs, the helper signs in by itself (unattended runs);
// - signing in writes the enrollment receipt the server checks (server/login_life.h hasEnrollment), HOME's
//   .nexus/server/harness/mock/<account>/.nexus-enrolled holding "mock", and exits 0. Nothing else is written; no
//   credential exists. A sign-out removes the receipt as for any helper's provider.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::server {

// How long --auto waits for the page to be fetched before it signs in by itself. A judgement: a browser the window
// asked to open the page fetches it well within this; a run with no browser waits no longer than this.
constexpr std::uint64_t kMockAutoMs = 3000;

// The answer to one HTTP request head for the page at `path` (/nexus-signin/<64 hex>): a GET of the path is the page
// (with --auto, already signed in), a POST of it signs in, anything else is 404. Pure.
struct MockPageAnswer {
    std::string response;   // the whole HTTP response
    bool signedIn = false;
};
MockPageAnswer mockSignInPage(std::string_view request, std::string_view path, const std::string& account, bool autoSignIn);

// `nexus server mock-signin --account NAME [--auto]`: argv[0] is the verb. Exits 0 once signed in; 1 on a failure or
// at the sign-in deadline; 2 on bad arguments.
int mockSigninMain(int argc, char** argv);

} // namespace nexus::server
