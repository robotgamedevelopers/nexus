// Unit tests of the server's client UI bundle (src/server/ui_bundle_source.h): the bundle applied on its machine,
// else the packaged rules handed in; read again only when the file changed; a change of stamp said once. Its file is in
// the test's own working directory; the packaged rules are the test's own text. No clock, no socket.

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
    int packagedReads = 0;
    nexus::server::UiBundleSource source(path, [&](std::string&) {
        ++packagedReads;
        return std::string("{\"packaged\":true}");
    });

    // No applied bundle: the packaged rules, said as a change once.
    CHECK(source.refresh());
    CHECK(source.stamp() == nexus::sync::uiBundleStamp("{\"packaged\":true}"));
    CHECK(!source.refresh());
    CHECK(packagedReads == 1);

    // A deploy writes the applied bundle: read, a change.
    write(path, "{\"applied\":1}");
    CHECK(source.refresh());
    CHECK(source.bundle()->bytes == "{\"applied\":1}");
    CHECK(!source.refresh());

    // Another apply of another size: a change again.
    write(path, "{\"applied\":22}");
    CHECK(source.refresh());
    CHECK(source.stamp() == nexus::sync::uiBundleStamp("{\"applied\":22}"));

    // The file removed: the packaged rules again.
    std::filesystem::remove(path);
    CHECK(source.refresh());
    CHECK(source.bundle()->bytes == "{\"packaged\":true}");

    // A server whose packaged rules cannot be made, and no file: no bundle, and why.
    nexus::server::UiBundleSource none("", [](std::string& why) {
        why = "the packaged rules lack client.star";
        return std::string();
    });
    std::string why;
    CHECK(!none.refresh(&why));
    CHECK(none.bundle() == nullptr);
    CHECK(why.find("client.star") != std::string::npos);

    if (failures != 0) {
        std::fprintf(stderr, "ui_bundle_source_test: %d failures\n", failures);
        return 1;
    }
    std::printf("ui_bundle_source_test: ok\n");
    return 0;
}
