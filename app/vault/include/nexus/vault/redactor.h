#pragma once

#include <array>
#include <cstddef>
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

    void add_secret(std::string_view name, const SecretBytes& value);
    void add_secret_view(std::string_view name, std::string_view value);
    // `values` become the only secrets under `name`, in one step: what else it had is dropped and wiped. For a secret
    // that changes again and again, so that the table does not grow without end.
    void set_secret_views(std::string_view name, const std::vector<std::string_view>& values);
    // The value itself and none of its other forms, however short it is.
    void add_exact(std::string_view name, const SecretBytes& value);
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
        // Index of needles of at least two bytes, by their first byte. Built with the rules, not on each feed.
        std::array<std::vector<std::size_t>, 256> by_first{};
        ~NeedleTable();
    };

    // Every form of `value` the scrub looks for, to be shown as <name>.
    void add_candidates(std::string_view name, std::string_view value, std::vector<Candidate>& added) const;
    // Puts `added` into the table; what is shown as `instead_of` and is not among them goes (empty: nothing goes).
    void put(std::vector<Candidate> added, const std::string& instead_of);
    std::shared_ptr<const NeedleTable> snapshot() const;
    // at_end is false only when feed still holds bytes after this slice.
    void scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                         std::string& out, std::vector<std::size_t>* cuts = nullptr,
                         bool at_end = true) const;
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
    bool mark_cut() { return cuts_.mark(buffer_.size()); }
    std::vector<std::size_t> take_cuts() { return cuts_.take(); }
    // Input still buffered, or inside a private key block or a secret token whose rest is swallowed as it comes.
    bool holds_input() const {
        return !buffer_.empty() || !swallow_hold_.empty() || pem_.active || swallowing_secret_token_;
    }

private:
    const Redactor& redactor_;
    std::string buffer_;
    // Bytes kept while a swallow is still a partial needle. finish() drops them.
    std::string swallow_hold_;
    StreamRedactionCuts cuts_;
    bool swallowing_secret_token_ = false;
    pem_scan::PemStreamState pem_;
};

} // namespace nexus::app::vault
