// Unit tests of the server's client UI bundle (src/server/ui_bundle_source.h): the bundle applied on its machine, or
// none; read again only when the file changed; a change of stamp said once. Its file is in the test's own working
// directory. No clock, no socket.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "server/ui_bundle_source.h"
#include "sync/ui_bundle.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

void write(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

} // namespace

int main() {
    const std::string path = "policy.bundle.json";
    std::filesystem::remove(path);
    nexus::server::UiBundleSource source(path);

    // No applied bundle: none, never the packaged rules (which the window on this machine would write as applied).
    CHECK(!source.refresh());
    CHECK(source.bundle() == nullptr);
    CHECK(!source.refresh());

    // A deploy writes the applied bundle: read, a change.
    write(path, "{\"applied\":1}");
    CHECK(source.refresh());
    CHECK(source.bundle()->bytes == "{\"applied\":1}");
    CHECK(source.stamp() == nexus::sync::uiBundleStamp("{\"applied\":1}"));
    CHECK(!source.refresh());

    // Another apply of another size: a change again.
    write(path, "{\"applied\":22}");
    CHECK(source.refresh());
    CHECK(source.stamp() == nexus::sync::uiBundleStamp("{\"applied\":22}"));

    // The file removed: none from now, said once.
    std::filesystem::remove(path);
    CHECK(source.refresh());
    CHECK(source.bundle() == nullptr);
    CHECK(!source.refresh());

    // A server with no home: none.
    nexus::server::UiBundleSource homeless("");
    CHECK(!homeless.refresh());
    CHECK(homeless.bundle() == nullptr);

    if (failures != 0) {
        std::fprintf(stderr, "ui_bundle_source_test: %d failures\n", failures);
        return 1;
    }
    std::printf("ui_bundle_source_test: ok\n");
    return 0;
}
