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
#include "common/redaction_cuts.h"
#include "common/structural_scan.h"

namespace nexus::app::vault {

struct RedactRule {
    std::string name;
    std::string needle;
};

struct RedactScratch {
    std::string work;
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

// Linear-time secret redactor, two passes that each go once from left to right:
//  1. Registered secret values (and their base64 / base64url / hex / URL-encoded variants) become `<NAME>`: the longest
//     one that begins at a place gives the name, and values that overlap are hidden together, to the last one's end.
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
        std::vector<Candidate> rules;                 // by first byte, the longest first
        std::array<std::size_t, 257> first_with{};    // rules[first_with[b], first_with[b + 1]) begin with byte b
        ~NeedleTable();
    };

    std::shared_ptr<const NeedleTable> snapshot() const;
    void add_rules(std::vector<Candidate> added);
    static std::size_t hide_values(const NeedleTable& tbl, std::string_view text, bool last, std::size_t& covered,
                                   std::string& out, StreamRedactionCuts* cuts);

    mutable std::mutex mu_;
    RedactorConfig cfg_;
    std::shared_ptr<const NeedleTable> table_;
};

// The redactor over output that comes in pieces, cut anywhere: all it returns, with finish(), is what scrub() gives for
// the whole. Each pass decides a place only once nothing that begins there can still be open (structural_scan.h says the
// rule), and holds the text from there on.
class StreamRedactor {
public:
    explicit StreamRedactor(const Redactor& redactor);
    ~StreamRedactor();

    std::string feed(std::string_view chunk);
    std::string finish();
    // Marks the end of the input so far: take_cuts() then says where that is in the next output. false: nothing is held.
    bool mark_cut();
    std::vector<std::size_t> take_cuts();
    // Input still buffered, or inside a private key block or a secret whose rest is dropped as it comes.
    bool holds_input() const { return !buffer_.empty() || structural_.holds_input(); }

private:
    std::string pass(std::string_view chunk, bool last);

    const Redactor& redactor_;
    std::string buffer_;             // held by the first pass
    std::size_t covered_ = 0;        // how much of its front belongs to a value already named
    StreamRedactionCuts cuts_;
    structural_scan::StructuralStream structural_;
    std::vector<std::size_t> finish_cuts_;
};

} // namespace nexus::app::vault
