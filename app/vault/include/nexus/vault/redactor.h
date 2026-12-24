#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nexus/vault/types.h"
#include "common/pem_scan.h"
#include "common/redaction_cuts.h"

namespace nexus::app::vault {

struct RedactRule {
    std::string name;
    std::string needle;
};

struct RedactScratch {
    std::string work;
    std::string tmp;
    std::string repl;
    ~RedactScratch();
};

struct RedactorConfig {
    // Minimum raw secret length to register for variant expansion / unprompted scanning (short values explicitly
    // handed in exec can set min_exact_len lower if needed, while general scans avoid scrubbing short English words).
    std::size_t min_secret_len = 6;
    bool expand_base64 = true;
    bool expand_hex = true;
    bool expand_url_encoded = true;
    bool scrub_structural_keys = true;
};

// High-speed linear-time secret redactor:
//  1. Scrubs exact registered secret values (and their base64 / base64url / hex / URL-encoded variants) longest-first
//     using `<NAME>` (or `[REDACTED:<NAME>]`) labels.
//  2. Scrubs structural secret & private-key patterns in a single linear pass (no std::regex / zero ReDoS risk):
//     PEM private key blocks, AGE-SECRET-KEY(-PQ)-1..., NXKEY-SECRET-..., Anthropic sk-ant-..., OpenAI sk-proj-/sk-...,
//     GitHub ghp_/gho_/ghu_/ghs_/ghr_/github_pat_, Slack xox[baprs]-..., JWT eyJ..., AWS AKIA/ASIA..., Google AIza...,
//     Discord bot tokens, and HTTP Authorization Bearer/Basic credentials.
class Redactor {
public:
    explicit Redactor(RedactorConfig cfg = {});
    ~Redactor();

    // With a `scope` (whose secret it is), a new value of the same name and scope takes an old one's place: the newest
    // kKeptValues are scrubbed, for what was written before may still be read. Without one, every value is kept.
    static constexpr std::size_t kKeptValues = 8;
    void add_secret(std::string_view name, const SecretBytes& value, std::string_view scope = {});
    void add_secret_view(std::string_view name, std::string_view value, std::string_view scope = {});
    std::size_t rule_count() const { return snapshot()->rules.size(); }
    void clear();

    std::string scrub(std::string_view input) const;
    void scrub_into(std::string_view input, RedactScratch& scratch, std::string& out) const;

private:
    friend class StreamRedactor;
    struct Candidate {
        std::string needle;
        std::string replacement;
        std::string scope;          // the scope and name it is a value of, empty for one kept for good
        std::uint64_t added = 0;    // which value of it, counted
    };
    struct NeedleTable {
        std::vector<Candidate> rules;
        ~NeedleTable();
    };

    std::shared_ptr<const NeedleTable> snapshot() const;
    void scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                         std::string& out, std::vector<std::size_t>* cuts = nullptr) const;
    std::size_t max_holdback_len_with(const NeedleTable& tbl, std::string_view tail) const;

    mutable std::mutex mu_;
    RedactorConfig cfg_;
    std::uint64_t adds_ = 0;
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
    bool mark_cut() { return cuts_.mark(buffer_.size()); }
    std::vector<std::size_t> take_cuts() { return cuts_.take(); }
    // Input still buffered, or inside a private key block or a secret token whose rest is swallowed as it comes.
    bool holds_input() const { return !buffer_.empty() || pem_.active || swallowing_secret_token_; }

private:
    const Redactor& redactor_;
    std::string buffer_;
    StreamRedactionCuts cuts_;
    bool swallowing_secret_token_ = false;
    pem_scan::PemStreamState pem_;
};

} // namespace nexus::app::vault
