#include "capabilities.h"
#include "json_mini.h"
#include "utf8_unicode.h"

namespace nexus::capabilities {

namespace {

bool is_ascii_alpha(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool is_ascii_digit(char c) {
    return c >= '0' && c <= '9';
}

}  // namespace

Registry default_registry() {
    return Registry{"postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable", "NOVA_PG_CONFIG_PASSWORD"};
}

bool is_secret_name(std::string_view s) {
    if (s.empty()) {
        return false;
    }
    if (!is_ascii_alpha(s[0]) && s[0] != '_') {
        return false;
    }
    for (std::size_t i = 1; i < s.size(); ++i) {
        char c = s[i];
        if (!is_ascii_alpha(c) && !is_ascii_digit(c) && c != '_') {
            return false;
        }
    }
    return true;
}

ReadRegistryResult read_registry(std::string_view server_dir) {
    ReadRegistryResult res;
    res.registry = default_registry();
    if (server_dir.find('\0') != std::string_view::npos) {
        res.error = "CONFIG REFUSED: nova-registry.json in the server directory must be this login's, writable by no one else: invalid path containing NUL byte";
        return res;
    }
    std::string path = detail::filepath_join(server_dir, "nova-registry.json");
    ReadOwnedResult owned = read_owned(path, 64u << 10);
    if (!owned.ok) {
        if (owned.not_found) {
            res.ok = true;
            return res;
        }
        res.error = "CONFIG REFUSED: nova-registry.json in the server directory must be this login's, writable by no one else: " + owned.error;
        return res;
    }

    detail::JsonValue doc;
    std::string json_err;
    const std::string bad_shape =
        "CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}";
    if (!detail::parse_json(owned.data, doc, json_err)) {
        res.error = bad_shape;
        return res;
    }
    if (doc.kind == detail::JsonValue::Kind::object_v) {
        for (const auto& m : doc.object_val) {
            if (detail::equal_fold(m.key, "dsn")) {
                if (m.value.kind == detail::JsonValue::Kind::null_v) {
                    continue;
                }
                if (m.value.kind != detail::JsonValue::Kind::string_v) {
                    res.error = bad_shape;
                    return res;
                }
                res.registry.dsn = m.value.string_val;
            } else if (detail::equal_fold(m.key, "passwordSecret")) {
                if (m.value.kind == detail::JsonValue::Kind::null_v) {
                    continue;
                }
                if (m.value.kind != detail::JsonValue::Kind::string_v) {
                    res.error = bad_shape;
                    return res;
                }
                res.registry.password_secret = m.value.string_val;
            }
        }
    } else if (doc.kind != detail::JsonValue::Kind::null_v) {
        res.error = bad_shape;
        return res;
    }

    if (res.registry.dsn.empty() || !is_secret_name(res.registry.password_secret)) {
        res.error = bad_shape;
        return res;
    }
    res.ok = true;
    return res;
}

std::string password_script(const Registry& r) {
    return "NOVA_PG_PASSWORD=\"$" + r.password_secret + "\"; unset " + r.password_secret +
           "; export NOVA_PG_PASSWORD; exec \"$@\"";
}

}  // namespace nexus::capabilities
