#pragma once

// A wrapping-key store in memory, for tests and the walk: no keychain, no file outside the test's directory.

#include <functional>
#include <map>
#include <string>
#include <string_view>

#include "nexus/vault/wrap.h"

namespace wrapfake {

class MemoryWrapKeyStore final : public nexus::app::vault::WrapKeyStore {
public:
    using SecretBytes = nexus::app::vault::SecretBytes;
    using WrapRead = nexus::app::vault::WrapRead;

    WrapRead read(std::string_view id, SecretBytes& key_out, std::string& why) override {
        ++reads;
        key_out.clear();
        if (fail_reads) {
            why = "the test store refuses reads";
            return WrapRead::failed;
        }
        auto it = items.find(std::string(id));
        if (it == items.end()) return WrapRead::missing;
        key_out = it->second;
        return WrapRead::found;
    }
    bool add(std::string_view id, const SecretBytes& key, std::string& why) override {
        ++adds;
        if (fail_adds) {
            why = "the test store refuses adds";
            return false;
        }
        if (items.count(std::string(id)) != 0) {
            why = "an item is already there, and is not written over";
            return false;
        }
        items.emplace(std::string(id), key);
        if (on_add) on_add(std::string(id));
        return true;
    }
    std::string where(std::string_view id) const override { return "the test store (item " + std::string(id) + ")"; }

    std::map<std::string, SecretBytes> items;
    bool fail_reads = false;
    bool fail_adds = false;
    int reads = 0;
    int adds = 0;
    std::function<void(const std::string&)> on_add;
};

} // namespace wrapfake
