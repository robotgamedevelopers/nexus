#include "capabilities.h"
#include "json_mini.h"

#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

namespace {

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool hex_decode(std::string_view hex, std::string& out) {
    out.clear();
    if (hex == "-") {
        return true;
    }
    if (hex.size() % 2 != 0) {
        return false;
    }
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = hex_nibble(hex[i]);
        int lo = hex_nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::string hex_encode(std::string_view s) {
    if (s.empty()) {
        return "-";
    }
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        out.push_back(kHex[(c >> 4) & 0x0Fu]);
        out.push_back(kHex[c & 0x0Fu]);
    }
    return out;
}

}  // namespace

int main() {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) {
            continue;
        }
        std::istringstream iss(line);
        std::string op;
        iss >> op;
        if (op == "GRANTED") {
            std::string hdir, hprin, hcap;
            std::string dir, prin, cap_name;
            if (!(iss >> hdir >> hprin >> hcap) || !hex_decode(hdir, dir) || !hex_decode(hprin, prin) ||
                !hex_decode(hcap, cap_name)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            bool ok = nexus::capabilities::granted(dir, prin, cap_name);
            std::cout << (ok ? "1" : "0") << "\n";
        } else if (op == "REFUSAL") {
            std::string hdir, hprin, hcap;
            std::string dir, prin, cap_name;
            if (!(iss >> hdir >> hprin >> hcap) || !hex_decode(hdir, dir) || !hex_decode(hprin, prin) ||
                !hex_decode(hcap, cap_name)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            std::string got = nexus::capabilities::refusal(dir, prin, cap_name);
            std::cout << hex_encode(got) << "\n";
        } else if (op == "WAYOUT") {
            std::string hhow, hwhat;
            std::string how, what;
            if (!(iss >> hhow >> hwhat) || !hex_decode(hhow, how) || !hex_decode(hwhat, what)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            std::cout << hex_encode(nexus::capabilities::way_out(how, what)) << "\n";
        } else if (op == "HINTS") {
            std::string htext;
            std::string text;
            if (!(iss >> htext) || !hex_decode(htext, text)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            std::cout << hex_encode(nexus::capabilities::nexus_hints(text)) << "\n";
        } else if (op == "HINTCALL") {
            std::string hfam, hrest;
            std::string fam, rest;
            if (!(iss >> hfam >> hrest) || !hex_decode(hfam, fam) || !hex_decode(hrest, rest)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            std::string out;
            if (nexus::capabilities::hint_call(fam, rest, out)) {
                std::cout << "1 " << hex_encode(out) << "\n";
            } else {
                std::cout << "0\n";
            }
        } else if (op == "REGISTRY") {
            std::string hdir;
            std::string dir;
            if (!(iss >> hdir) || !hex_decode(hdir, dir)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            auto r = nexus::capabilities::read_registry(dir);
            if (r.ok) {
                std::cout << "1 " << hex_encode(r.registry.dsn) << " " << hex_encode(r.registry.password_secret)
                          << "\n";
            } else {
                std::cout << "0 " << hex_encode(r.error) << "\n";
            }
        } else if (op == "JSONSTR") {
            std::string hjson;
            std::string raw;
            if (!(iss >> hjson) || !hex_decode(hjson, raw)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            nexus::capabilities::detail::JsonValue v;
            std::string err;
            if (nexus::capabilities::detail::parse_json(raw, v, err) &&
                v.kind == nexus::capabilities::detail::JsonValue::Kind::string_v) {
                std::cout << "1 " << hex_encode(v.string_val) << "\n";
            } else {
                std::cout << "0\n";
            }
        } else if (op == "JSONVALID") {
            std::string hjson;
            std::string raw;
            if (!(iss >> hjson) || !hex_decode(hjson, raw)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            nexus::capabilities::detail::JsonValue v;
            std::string err;
            std::cout << (nexus::capabilities::detail::parse_json(raw, v, err) ? "1" : "0") << "\n";
        } else if (op == "PASSWDSCRIPT") {
            std::string hdsn, hsec;
            std::string dsn, sec;
            if (!(iss >> hdsn >> hsec) || !hex_decode(hdsn, dsn) || !hex_decode(hsec, sec)) {
                std::cout << "ERR bad_args\n";
                continue;
            }
            nexus::capabilities::Registry reg{dsn, sec};
            std::cout << hex_encode(nexus::capabilities::password_script(reg)) << "\n";
        } else {
            std::cout << "ERR unknown_op\n";
        }
        std::cout.flush();
    }
    return 0;
}
