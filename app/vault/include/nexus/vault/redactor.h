#pragma once

#include "common/pem_scan.h"
#include "nexus/vault/types.h"

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::vault {

struct RedactorConfig {
    bool expand_base64 = true;
    bool expand_hex = true;
    bool expand_url_encoded = true;
    bool scrub_structural_keys = true;
    std::size_t min_secret_len = 6;
};

struct RedactScratch {
    std::string work;
    std::string tmp;
    std::string repl;
    ~RedactScratch();
};

class Redactor {
public:
    explicit Redactor(RedactorConfig cfg = {});
    Redactor(const Redactor& o) : cfg_(o.cfg_), table_(o.snapshot()) {}
    ~Redactor();

    void add_secret(std::string_view name, const SecretBytes& value);
    void add_secret_view(std::string_view name, std::string_view value);
    void clear();

    std::string scrub(std::string_view input) const;
    void scrub_into(std::string_view input, RedactScratch& scratch, std::string& out) const;

private:
    friend class StreamRedactor;
    struct Candidate {
        std::string needle;
        std::string replacement;
    };
    struct NeedleTable {
        std::vector<Candidate> rules;
        std::size_t max_literal_len = 0;
        ~NeedleTable();
    };

    std::shared_ptr<const NeedleTable> snapshot() const;
    void scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                         std::string& out) const;
    std::size_t max_holdback_len_with(const NeedleTable& tbl, std::string_view tail) const;

    mutable std::mutex mu_;
    RedactorConfig cfg_;
    std::shared_ptr<const NeedleTable> table_;
};

// Streaming wrapper with safe suffix holdback so neither split exact secrets, encoded variants, nor multi-line
// PEM private keys / structural tokens leak across arbitrary chunk boundaries.
class StreamRedactor {
public:
    explicit StreamRedactor(const Redactor& redactor);
    ~StreamRedactor();

    std::string feed(std::string_view chunk);
    std::string finish();

private:
    const Redactor& redactor_;
    std::string buffer_;
    bool swallowing_secret_token_ = false;
    pem_scan::PemStreamState pem_;
};

} // namespace nexus::app::vault
