#pragma once

#include <array>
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

    // With a `scope` (the seat that holds it), a new value of the same name takes the old one's place, a value too short to
    // scrub too. What it replaced may still be in a file or a reply, so the newest replaced values are scrubbed as well: at
    // most kReplacedValues of a name, and of one seat no more than kReplacedBytes and kReplacedRules in all their
    // encodings, the oldest dropped first. A current value is never dropped. Without a scope every value is kept.
    static constexpr std::size_t kReplacedValues = 7;
    static constexpr std::size_t kReplacedBytes = 1024 * 1024;
    static constexpr std::size_t kReplacedRules = 1024;
    void add_secret(std::string_view name, const SecretBytes& value, std::string_view scope = {});
    void add_secret_view(std::string_view name, std::string_view value, std::string_view scope = {});
    std::size_t rule_count() const { return snapshot()->rules.size(); }
    std::size_t rule_bytes() const {
        std::size_t n = 0;
        for (const auto& r : snapshot()->rules) n += r.needle.size();
        return n;
    }
    // `values` become the only secrets under `name`, in one step: what else it had is dropped and wiped. For a secret
    // that changes again and again, so that the table does not grow without end.
    void set_secret_views(std::string_view name, const std::vector<std::string_view>& values);
    // The value itself and none of its other forms, however short it is.
    void add_exact(std::string_view name, const SecretBytes& value);
    void clear();

    std::string scrub(std::string_view input) const;
    void scrub_into(std::string_view input, RedactScratch& scratch, std::string& out) const;
    // The secrets it was given, and nothing for its look alone: for an AI's own files and what its own commands print.
    std::string scrub_known(std::string_view input) const;

private:
    friend class StreamRedactor;
    struct Candidate {
        std::string needle;
        std::string replacement;
        std::string scope;          // the seat, empty for one kept for good
        std::string of;             // the seat and the name it is a value of
        std::uint64_t added = 0;    // which value, counted over all
        bool raw = false;           // the value itself, not an encoding of it
    };
    struct NeedleTable {
        std::vector<Candidate> rules;
        // Index of needles of at least two bytes, by their first byte. Built with the rules, not on each feed.
        std::array<std::vector<std::size_t>, 256> by_first{};
        ~NeedleTable();
    };

    // Every form of `value` the scrub looks for, to be shown as <name>.
    void add_candidates(std::string_view name, std::string_view value, std::vector<Candidate>& added) const;
    // Puts `added` into the table. `value` under `name` of the seat `scope`: add_secret_view's rules for what it replaces.
    // `instead_of`: what is shown as that, belongs to no seat and is not among them goes (empty: nothing goes).
    void add_rules(std::vector<Candidate> added, std::string_view name, std::string_view value, std::string_view scope,
                   const std::string& instead_of);
    std::shared_ptr<const NeedleTable> snapshot() const;
    // at_end is false only when feed still holds bytes after this slice.
    void scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                         std::string& out, std::vector<std::size_t>* cuts = nullptr,
                         bool at_end = true, bool shapes = true, std::string_view before = {}) const;
    std::size_t max_holdback_len_with(const NeedleTable& tbl, std::string_view tail, bool shapes = true) const;

    mutable std::mutex mu_;
    RedactorConfig cfg_;
    std::uint64_t adds_ = 0;
    std::map<std::string, std::uint64_t> current_;     // by seat and name: the value in force
    std::shared_ptr<const NeedleTable> table_;
};

// Streaming wrapper with safe suffix holdback so neither split exact secrets, encoded variants, nor multi-line
// PEM private keys / structural tokens leak across arbitrary chunk boundaries.
class StreamRedactor {
public:
    // `shapes` false: as Redactor::scrub_known.
    explicit StreamRedactor(const Redactor& redactor, bool shapes = true);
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
    std::string scrub_slice(const Redactor::NeedleTable& tbl, std::string_view slice, std::vector<std::size_t>* cuts, bool at_end) const;
    void gave(std::string_view out);

    const Redactor& redactor_;
    const bool shapes_;
    std::string gave_;  // the last of what was given on, for a header's name before a credential that is still to come
    std::string buffer_;
    // Bytes kept while a swallow is still a partial needle. finish() drops them.
    std::string swallow_hold_;
    StreamRedactionCuts cuts_;
    bool swallowing_secret_token_ = false;
    pem_scan::PemStreamState pem_;
};

} // namespace nexus::app::vault
