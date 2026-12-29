// The ai_info record (app/sync/ai_info.h): every field survives the wire, a cut or altered record is refused whole,
// and its facts are what a window's Starlark reads. Pure: no store, no clock.
#include "ai_info.h"
#include "picker_info.h"
#include "sync_facts.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

using namespace nexus::app;
using namespace nexus::app::sync;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "AI INFO FAILED: %s\n", what);
    std::exit(1);
}

AiInfoRecord sample() {
    AiInfoRecord r;
    r.ai = "ada";
    r.order = 2;
    r.can_auto_account = true;
    r.accounts = {{"work", "Work", "pat@example.test", "claude", true}, {"spare", "", "", "codex", false}};
    r.readiness = AiReadiness::NotReady;
    r.cause.check = "cwd";
    r.cause.harness = "claude";
    r.cause.account = "work";
    r.cause.path = "/w/ada";
    r.cause.error = "EPERM";
    r.cause.place = "other";
    r.cause.opened = false;
    r.cause.machine = "attic";
    r.cause.default_home = "/home/pat/NexusWorkspaces/ada";
    return r;
}

}  // namespace

// The records the pickers choose from (picker_info.h): every field over the wire, and a cut, a longer, an unknown and
// an empty one refused.
static void test_picker_records() {
    const ModelCatalogRecord catalog{"claude", "main",
                                     {{"opus", "", "", "claude-opus-5-6", "high", {"low", "high"}}, {"fable", "fable", "1m", "", "", {}}}};
    const ArchivedSessionRecord archived{7, "alpha", "tidy up"};
    ModelCatalogRecord c;
    ArchivedSessionRecord a;
    auto bytes = encode_model_catalog_record(catalog);
    check(decode_model_catalog_record(bytes, c) && c == catalog, "a catalog over the wire");
    bool cut = false;
    for (std::size_t n = 0; n < bytes.size(); ++n) cut |= decode_model_catalog_record(nexus::app::store::ByteSpan(bytes.data(), n), c);
    check(!cut, "a cut catalog is refused");
    bytes.push_back(0u);
    check(!decode_model_catalog_record(bytes, c), "a longer catalog is refused");
    bytes = encode_archived_session_record(archived);
    check(decode_archived_session_record(bytes, a) && a == archived, "an archived session over the wire");
    cut = false;
    for (std::size_t n = 0; n < bytes.size(); ++n) cut |= decode_archived_session_record(nexus::app::store::ByteSpan(bytes.data(), n), a);
    bytes[0] = 9u;
    check(!cut && !decode_archived_session_record(bytes, a), "a cut or an unknown one is refused");
    check(!decode_archived_session_record(encode_archived_session_record({0, "alpha", "x"}), a) &&
              !decode_archived_session_record(encode_archived_session_record({7, "", "x"}), a),
          "and one of no session or no AI");
}

int main() {
    test_picker_records();
    const AiInfoRecord rec = sample();
    const store::Bytes bytes = encode_ai_info_record(rec);
    AiInfoRecord back;
    check(decode_ai_info_record(bytes, back) && back == rec, "every field survives");

    for (std::size_t n = 0; n < bytes.size(); ++n) {
        AiInfoRecord kept = rec;
        check(!decode_ai_info_record(store::ByteSpan(bytes.data(), n), kept), "a cut record is refused");
        check(kept == rec, "a refused record leaves what was held");
    }
    store::Bytes longer = bytes;
    longer.push_back(0);
    check(!decode_ai_info_record(longer, back), "bytes past the end are refused");

    // A count of accounts far past the record's bytes ends at the first missing one.
    store::Writer w;
    w.u8(1u);
    w.str("ada");
    w.u32(0);
    w.u8(0);
    w.u32(0xFFFFFFFFu);
    check(!decode_ai_info_record(w.take(), back), "a count with nothing behind it is refused");

    // A later server's readiness claims least.
    AiInfoRecord plain;
    plain.ai = "ada";
    store::Bytes later = encode_ai_info_record(plain);
    const std::size_t at = 1 + 4 + 3 + 4 + 1 + 4;   // version, ai, order, auto, no accounts
    later[at] = 9;
    check(decode_ai_info_record(later, back) && back.readiness == AiReadiness::Unknown, "an unknown readiness");

    store::Record row;
    row.key = "ada";
    row.value = bytes;
    const auto facts = record_facts_json(kKindAiInfo, row);
    check(sync_facts_kind(kKindAiInfo) && facts.has_value(), "ai_info is a kind sync_facts reads");
    for (const char* want : {"\"order\":2", "\"can_auto_account\":true", "\"needs_sign_in\":true", "\"readiness\":\"not_ready\"",
                             "\"check\":\"cwd\"", "\"opened\":false", "\"email\":\"pat@example.test\""}) {
        check(facts->find(want) != std::string::npos, want);
    }
    std::printf("ai_info: passed\n");
    return 0;
}
