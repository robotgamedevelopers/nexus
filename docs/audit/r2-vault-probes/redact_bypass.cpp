// Audit round 2 probe (vault slice): redaction bypass by encoding, splitting and unicode.
// A synthetic value is registered with vault::Redactor; each line prints whether a transformed copy of it survives scrub.
#include "nexus/vault/crypto.h"
#include "nexus/vault/redactor.h"

#include <cstdio>
#include <string>

using namespace nexus::app::vault;

namespace {
std::string upper(std::string s) { for (char& c : s) if (c >= 'a' && c <= 'f') c = char(c - 32); return s; }
std::string b64(std::string_view s) { return crypto::base64_encode(s.data(), s.size(), true); }
std::string wrap76(std::string s) { std::string o; for (std::size_t i = 0; i < s.size(); i += 76) { o += s.substr(i, 76); o += "\n"; } return o; }
int leaks = 0;
void check(const Redactor& r, const char* label, const std::string& text, const std::string& needle) {
    const std::string out = r.scrub(text);
    const bool leaked = out.find(needle) != std::string::npos;
    if (leaked) ++leaks;
    std::printf("%-44s %s\n", label, leaked ? "LEAKED" : "redacted");
}
} // namespace

int main() {
    // Synthetic test value (not a real credential), long enough to wrap at 76 base64 columns.
    const std::string v = "synthetic/probe+value-0123456789abcdefghijklmnopqrstuvwxyz-ABCDEFGH";
    Redactor r;
    r.add_secret_view("PROBE", v);
    check(r, "exact", "x " + v + " y", v);
    check(r, "base64 offset 0", b64(v), b64(v).substr(0, 40));
    {
        const std::string e = b64("u:" + v);  // as in HTTP Basic user:token, outside an Authorization header
        check(r, "base64 offset 2 (\"u:\"+value)", "cred=" + e, e.substr(8, 40));
        const std::string e1 = b64("x" + v);
        check(r, "base64 offset 1 (\"x\"+value)", "blob " + e1, e1.substr(8, 40));
    }
    check(r, "base64 wrapped at 76 cols (GNU base64)", wrap76(b64(v)), b64(v).substr(0, 40));
    {
        const std::string h = crypto::hex_encode(v.data(), v.size());
        check(r, "hex lower", h, h);
        check(r, "hex UPPER (xxd -u, %X)", upper(h), upper(h));
    }
    check(r, "JSON \\/ escaped slash", "{\"k\":\"synthetic\\/probe+value-0123456789abcdefghijklmnopqrstuvwxyz-ABCDEFGH\"}",
          "probe+value-0123456789abcdefghijklmnopqrstuvwxyz");
    std::printf("leaks=%d\n", leaks);
    return 0;
}
