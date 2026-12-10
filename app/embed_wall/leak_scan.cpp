// nexus embed, part B: the leak scan (leak_scan.h).
#include "leak_scan.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace nexus::app::embed_wall::leak {

std::string base64(std::string_view in, bool url, bool pad) {
    static const char* std_alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char* url_alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const char* a = url ? url_alpha : std_alpha;
    std::string out;
    std::size_t i = 0;
    while (i + 3 <= in.size()) {
        const unsigned v = (static_cast<unsigned>(static_cast<unsigned char>(in[i])) << 16) |
                           (static_cast<unsigned>(static_cast<unsigned char>(in[i + 1])) << 8) |
                           static_cast<unsigned>(static_cast<unsigned char>(in[i + 2]));
        out.push_back(a[(v >> 18) & 63]);
        out.push_back(a[(v >> 12) & 63]);
        out.push_back(a[(v >> 6) & 63]);
        out.push_back(a[v & 63]);
        i += 3;
    }
    const std::size_t rest = in.size() - i;
    if (rest == 1) {
        const unsigned v = static_cast<unsigned>(static_cast<unsigned char>(in[i])) << 16;
        out.push_back(a[(v >> 18) & 63]);
        out.push_back(a[(v >> 12) & 63]);
        if (pad) out += "==";
    } else if (rest == 2) {
        const unsigned v = (static_cast<unsigned>(static_cast<unsigned char>(in[i])) << 16) |
                           (static_cast<unsigned>(static_cast<unsigned char>(in[i + 1])) << 8);
        out.push_back(a[(v >> 18) & 63]);
        out.push_back(a[(v >> 12) & 63]);
        out.push_back(a[(v >> 6) & 63]);
        if (pad) out.push_back('=');
    }
    return out;
}

namespace {

std::string hex(std::string_view in, bool upper) {
    const char* h = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    for (char c : in) {
        const auto u = static_cast<unsigned char>(c);
        out.push_back(h[u >> 4]);
        out.push_back(h[u & 15]);
    }
    return out;
}

std::string url_encode(std::string_view in, bool upper) {
    const char* h = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    for (char c : in) {
        const auto u = static_cast<unsigned char>(c);
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '_' ||
            u == '.' || u == '~') {
            out.push_back(c);
        } else {
            out.push_back('%');
            out.push_back(h[u >> 4]);
            out.push_back(h[u & 15]);
        }
    }
    return out;
}

void add(std::vector<Form>& forms, std::string name, std::string bytes) {
    if (bytes.size() < 8) return;
    for (const Form& f : forms) {
        if (f.bytes == bytes) return;
    }
    forms.push_back({std::move(name), std::move(bytes)});
}

}  // namespace

std::vector<Form> forms_of(std::string_view token) {
    std::vector<Form> forms;
    if (token.size() < kMinToken) return forms;
    add(forms, "raw", std::string(token));
    add(forms, "base64", base64(token, false, true));
    add(forms, "base64-unpadded", base64(token, false, false));
    add(forms, "base64url", base64(token, true, true));
    add(forms, "base64url-unpadded", base64(token, true, false));
    add(forms, "hex-lower", hex(token, false));
    add(forms, "hex-upper", hex(token, true));
    add(forms, "url-encoded-upper", url_encode(token, true));
    add(forms, "url-encoded-lower", url_encode(token, false));
    // Inside a longer blob the token starts at byte offset 0, 1 or 2 of a 3-byte group. Encode it behind 0..2 filler
    // bytes and keep only the characters that depend on the token alone: drop the first group's characters that mix
    // in the filler, and the last group's that mix in what follows.
    for (int off = 0; off < 3; ++off) {
        for (bool url : {false, true}) {
            std::string padded(static_cast<std::size_t>(off), '\0');
            padded.append(token);
            std::string enc = base64(padded, url, false);
            const std::size_t lead = off == 0 ? 0 : (off == 1 ? 2 : 3);  // characters touching the filler
            const std::size_t total_bits = padded.size() * 8;
            const std::size_t full_chars = total_bits / 6;  // characters wholly from real bytes
            if (full_chars <= lead + 1) continue;
            std::string mid = enc.substr(lead, full_chars - lead);
            add(forms, std::string(url ? "base64url" : "base64") + "-at-offset-" + std::to_string(off), mid);
        }
    }
    return forms;
}

std::vector<Finding> scan_text(std::string_view text, const std::vector<Form>& forms, const std::string& where) {
    std::vector<Finding> out;
    for (const Form& f : forms) {
        if (!f.bytes.empty() && text.find(f.bytes) != std::string_view::npos) out.push_back({where, f.name});
    }
    return out;
}

std::vector<Finding> scan_paths(const std::vector<std::string>& paths, const std::vector<Form>& forms) {
    namespace fs = std::filesystem;
    std::vector<Finding> out;
    auto scan_file = [&](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        if (!in) {
            out.push_back({p.string(), "unreadable"});
            return;
        }
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        for (Finding& f : scan_text(text, forms, p.string())) out.push_back(std::move(f));
    };
    for (const std::string& root : paths) {
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(root, ec);
        if (ec || !fs::exists(st)) continue;  // nothing there: nothing leaked there
        if (fs::is_regular_file(st)) {
            scan_file(root);
            continue;
        }
        if (!fs::is_directory(st)) continue;
        fs::recursive_directory_iterator it(root, fs::directory_options::none, ec);
        if (ec) {
            out.push_back({root, "unreadable"});
            continue;
        }
        for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) {
                out.push_back({root, "unreadable"});
                break;
            }
            const fs::file_status es = it->symlink_status(ec);
            if (!ec && fs::is_regular_file(es)) scan_file(it->path());
        }
    }
    return out;
}

}  // namespace nexus::app::embed_wall::leak
