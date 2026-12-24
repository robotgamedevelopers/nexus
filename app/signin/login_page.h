// The private page a vendor's login is finished from, on the server's own loopback (v1.0.80 enroll.py Portal, Handler
// and PAGE), for a window on the server's machine: Codex, Grok and Muse. It shows the vendor's link, and the code to
// enter there; Codex's browser login goes on to the vendor's page by itself.
//
// Only the browser the window opened has it: its path holds 32 random bytes, given to the window that holds the flow
// alone, and the first browser to ask for it is given a cookie without which every other request is refused. Requests
// that name another host, or come from another site, are refused. Nothing of a request is ever logged.
//
// Pure: one request's bytes in, one answer's bytes out. login_run.cpp serves it.
#pragma once

#include "secrets.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace nexus::app::signin {

// The page's own words, from scripts/views/secret_words.star sign_in_page: "title", "heading", "account", "code", "link",
// and what its status line says: "waiting", "open", "saving", "done", "failed", "refused", "closed".
using PageWords = std::map<std::string, std::string>;

class LoginPage {
public:
    enum class Phase : std::uint8_t { Pending, Saving, SignedIn, Failed, Refused };
    struct Now {
        Phase phase = Phase::Pending;
        const SecretValue* link = nullptr;
        const SecretValue* code = nullptr;
    };

    // `random`: 64 lower-case hex bytes each, the path's, the cookie's and the nonce's. `follows`: the page goes on to the
    // link by itself.
    LoginPage(std::uint16_t port, std::string path_random, std::string cookie_random, std::string nonce, PageWords words,
              bool follows);

    std::string url() const { return "http://" + authority_ + path_; }

    struct Answer {
        bool whole = false;         // false: the request's head is not all there yet
        std::string bytes;          // what to answer with
        bool visited = false;       // the page itself was given, for the first time or again
        bool told_the_end = false;  // the browser has been told how the login ended
    };
    // What to answer to the bytes one connection sent so far.
    Answer answer(std::string_view request, const Now& now);

    static constexpr std::size_t kRequestBytes = 8192;

private:
    std::string reply(int status, std::string_view type, std::string_view body, bool cookie) const;
    std::string html() const;
    std::string status_json(const Now& now) const;
    std::string authority_;
    std::string path_;
    std::string cookie_;
    std::string nonce_;
    PageWords words_;
    bool follows_;
    bool claimed_ = false;
};

}  // namespace nexus::app::signin
