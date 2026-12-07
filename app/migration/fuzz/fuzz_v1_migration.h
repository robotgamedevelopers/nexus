#pragma once

#include "../v1_json.h"
#include "../v1_parsers.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace nexus::app::migration::fuzz {

inline void fuzz_one_input(const std::uint8_t* data, std::size_t size) {
    if (size == 0 || size > 256u * 1024u) return;
    const std::uint8_t selector = data[0] % 8u;
    const std::uint8_t* body = data + 1;
    const std::size_t body_len = size - 1;
    const std::string_view sv(reinterpret_cast<const char*>(body), body_len);

    switch (selector) {
        case 0: {
            // Untrusted v1 store snapshot + log binary split
            const std::size_t split = body_len / 2;
            const std::vector<std::uint8_t> snap(body, body + split);
            const std::vector<std::uint8_t> log(body + split, body + body_len);
            V1StoreState st;
            (void)parse_v1_store_bytes(snap, !snap.empty(), log, !log.empty(), st);
            break;
        }
        case 1: {
            V1NotesState notes;
            if (parse_v1_notes_text(sv, notes).ok()) {
                const std::string re = encode_v1_notes(notes);
                V1NotesState notes2;
                (void)parse_v1_notes_text(re, notes2);
            }
            break;
        }
        case 2: {
            V1Registry reg;
            if (parse_v1_accounts_json(sv, reg).ok()) {
                (void)validate_v1_registry(reg, "/Users/test");
            }
            break;
        }
        case 3: {
            V1Registry reg;
            if (parse_v1_ais_json(sv, reg).ok()) {
                (void)validate_v1_registry(reg, "/Users/test");
            }
            break;
        }
        case 4: {
            std::string canon;
            (void)parse_v1_credentials_json(sv, canon);
            V1ClientHomeState cli;
            (void)parse_v1_ui_layer(sv, sv, cli);
            break;
        }
        case 5: {
            V1SprintState sp;
            (void)parse_v1_sprint_bundle_json(sv, sp);
            break;
        }
        case 6: {
            V1ServerSettings srv;
            (void)parse_v1_server_config(sv, srv);
            V1DriverTable drv;
            (void)parse_v1_drivers(sv, drv);
            std::vector<V1CreditEntry> cred;
            (void)parse_v1_credits(sv, 1796000000ull, cred);
            std::vector<V1HouseRecord> house;
            (void)parse_v1_house(sv, house);
            break;
        }
        default: {
            V1ClientConfig cc;
            (void)parse_v1_client_config(sv, cc);
            std::vector<V1KeptDraft> kd;
            (void)parse_v1_kept_drafts(sv, kd);
            std::vector<V1ComposerEntry> ce;
            (void)parse_v1_composers(sv, ce);
            std::vector<std::string> ord;
            (void)parse_v1_tab_order(sv, ord);
            break;
        }
    }
}

} // namespace nexus::app::migration::fuzz
