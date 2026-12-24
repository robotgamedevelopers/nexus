#include "login_page.h"

#include "signin.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace nexus::app::signin {

namespace {

std::string html_text(std::string_view s) {
    std::string out;
    for (const char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += c;
        }
    }
    return out;
}

// A JSON string that may also stand inside a <script>: '<' never appears as itself. Added to `out`, so that one with
// room for it leaves no copy of a value behind.
void add_script_text(std::string_view s, std::string& out) {
    static constexpr char kHex[] = "0123456789abcdef";
    out += '"';
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || c == '"' || c == '\\' || c == '<' || c == '&' || u == 0x7f) {
            out += "\\u00";
            out += kHex[u >> 4];
            out += kHex[u & 15];
        } else {
            out += c;
        }
    }
    out += '"';
}

std::string script_text(std::string_view s) {
    std::string out;
    add_script_text(s, out);
    return out;
}

bool same_name(std::string_view a, std::string_view lower) {
    if (a.size() != lower.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const char c = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
        if (c != lower[i]) return false;
    }
    return true;
}

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

std::vector<std::string_view> headers_of(std::string_view head, std::string_view name) {
    std::vector<std::string_view> out;
    std::size_t at = head.find("\r\n");
    while (at != std::string_view::npos) {
        const std::size_t from = at + 2;
        at = head.find("\r\n", from);
        const std::string_view line = head.substr(from, at == std::string_view::npos ? at : at - from);
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos && same_name(line.substr(0, colon), name)) out.push_back(trimmed(line.substr(colon + 1)));
    }
    return out;
}

}  // namespace

LoginPage::LoginPage(std::uint16_t port, std::string path_random, std::string cookie_random, std::string nonce,
                     PageWords words, bool follows)
    : authority_("127.0.0.1:" + std::to_string(port)), path_("/nexus-signin/" + std::move(path_random)),
      cookie_(std::move(cookie_random)), nonce_(std::move(nonce)), words_(std::move(words)), follows_(follows) {}

std::string LoginPage::reply(int status, std::string_view type, std::string_view body, bool cookie) const {
    std::string out;
    out.reserve(body.size() + 1024);
    out += "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " No") + "\r\nContent-Type: " +
                      std::string(type) + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n";
    if (cookie) out += "Set-Cookie: nexus_signin=" + cookie_ + "; Path=" + path_ + "; HttpOnly; SameSite=Strict\r\n";
    out += "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n"
           "X-Frame-Options: DENY\r\nContent-Security-Policy: default-src 'none'; frame-ancestors 'none'; "
           "base-uri 'none'; connect-src 'self'; script-src 'nonce-" + nonce_ + "'; style-src 'nonce-" + nonce_ +
           "'; form-action 'none'\r\n\r\n";
    return out.append(body);
}

std::string LoginPage::html() const {
    const auto word = [&](const char* key) {
        const auto it = words_.find(key);
        return html_text(it == words_.end() ? std::string_view() : std::string_view(it->second));
    };
    std::string says = "{";
    for (const char* key : {"waiting", "open", "saving", "done", "failed", "refused", "closed"}) {
        const auto it = words_.find(key);
        says += (says.size() > 1 ? "," : "") + script_text(key) + ":" +
                script_text(it == words_.end() ? std::string_view() : std::string_view(it->second));
    }
    says += "}";
    return "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\">"
           "<title>" + word("title") + "</title><style nonce=\"" + nonce_ +
           "\">:root{color-scheme:light dark;font:17px Inter,Roboto,system-ui}body{max-width:32rem;margin:12vh auto;"
           "padding:0 1rem}code{font-size:1.4em}[hidden]{display:none}</style><h1>" + word("heading") + "</h1><p>" +
           word("account") + "</p><p id=\"status\" role=\"status\">" + word("waiting") + "</p><p id=\"verify\" hidden>" +
           word("code") + " <code id=\"code\"></code></p><p><a id=\"link\" target=\"_blank\" rel=\"noreferrer noopener\" "
           "hidden>" + word("link") + "</a></p><script nonce=\"" + nonce_ + "\">\nconst says = " + says +
           ", follows = " + (follows_ ? "true" : "false") + R"(;
const find = id => document.getElementById(id);
let over = false, offered = false;
const status = text => { if (find('status').textContent !== text) find('status').textContent = text; };
async function refresh() {
 try {
  const r = await fetch(location.pathname + '/status', {cache: 'no-store'});
  if (!r.ok) throw Error();
  const s = await r.json();
  find('link').hidden = !s.url;
  if (s.url) {
   find('link').href = s.url;
   if (follows && !offered) { location.replace(s.url); return; }
   if (!offered && document.activeElement === document.body) find('link').focus();
   offered = true;
  }
  find('verify').hidden = !s.code;
  find('code').textContent = s.code;
  over = s.says === 'done' || s.says === 'failed' || s.says === 'refused';
  status(says[s.says]);
 } catch { over = true; status(says.closed); }
 if (!over) setTimeout(refresh, 600);
}
refresh();
</script></html>
)";
}

std::string LoginPage::status_json(const Now& now) const {
    const bool pending = now.phase == Phase::Pending;
    const bool link = pending && now.link != nullptr && !now.link->empty();
    const bool code = pending && now.code != nullptr && !now.code->empty();
    const char* said = "waiting";
    switch (now.phase) {
        case Phase::Pending: said = link ? "open" : "waiting"; break;
        case Phase::Saving: said = "saving"; break;
        case Phase::SignedIn: said = "done"; break;
        case Phase::Failed: said = "failed"; break;
        case Phase::Refused: said = "refused"; break;
    }
    std::string out;
    out.reserve(6 * ((link ? now.link->size() : 0) + (code ? now.code->size() : 0)) + 128);
    out += "{\"says\":\"";
    out += said;
    out += "\",\"url\":";
    add_script_text(link ? std::string_view(now.link->bytes()) : std::string_view(), out);
    out += ",\"code\":";
    add_script_text(code ? std::string_view(now.code->bytes()) : std::string_view(), out);
    out += '}';
    return out;
}

LoginPage::Answer LoginPage::answer(std::string_view request, const Now& now) {
    Answer out;
    constexpr std::string_view kText = "text/plain; charset=utf-8";
    const auto refuse = [&](int status) {
        out.whole = true;
        out.bytes = reply(status, kText, {}, false);
        return out;
    };
    const std::size_t end = request.find("\r\n\r\n");
    if (end == std::string_view::npos) return request.size() >= kRequestBytes ? refuse(400) : out;
    const std::string_view head = request.substr(0, end + 2);
    const std::string_view line = head.substr(0, head.find("\r\n"));
    if (line.substr(0, 4) != "GET ") return refuse(404);
    const std::size_t space = line.find(' ', 4);
    if (space == std::string_view::npos || line.substr(space + 1, 7) != "HTTP/1.") return refuse(400);
    const std::string_view path = line.substr(4, space - 4);
    const std::vector<std::string_view> host = headers_of(head, "host");
    const std::vector<std::string_view> origin = headers_of(head, "origin");
    const std::vector<std::string_view> site = headers_of(head, "sec-fetch-site");
    const std::string status_path = path_ + "/status";
    const bool page = sameBytes(path, path_);
    if (host.size() != 1 || host.front() != authority_ || origin.size() > 1 ||
        (origin.size() == 1 && origin.front() != "http://" + authority_) ||
        (!site.empty() && site.front() == "cross-site") || (!page && !sameBytes(path, status_path))) {
        return refuse(404);
    }
    const bool claims = page && !claimed_;
    if (!claims) {
        std::size_t cookies = 0;
        bool ours = false;
        for (std::string_view all : headers_of(head, "cookie")) {
            while (!all.empty()) {
                const std::size_t semi = std::min(all.find(';'), all.size());
                const std::string_view one = trimmed(all.substr(0, semi));
                all.remove_prefix(std::min(semi + 1, all.size()));
                constexpr std::string_view kName = "nexus_signin=";
                if (one.substr(0, kName.size()) != kName) continue;
                ++cookies;
                ours = sameBytes(one.substr(kName.size()), cookie_);
            }
        }
        if (!claimed_ || cookies != 1 || !ours) return refuse(403);
    }
    out.whole = true;
    if (page) {
        claimed_ = true;
        out.visited = true;
        out.bytes = reply(200, "text/html; charset=utf-8", html(), claims);
        return out;
    }
    out.told_the_end = now.phase != Phase::Pending && now.phase != Phase::Saving;
    std::string body = status_json(now);
    out.bytes = reply(200, "application/json", body, false);
    wipeBytes(body);
    return out;
}

}  // namespace nexus::app::signin
