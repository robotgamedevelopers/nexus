// nexus application, layer A7: pure-C++ nexus_bsky, nexus_mail, and nexus_discord engines over PqTlsTransport.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

BrokerInfraResult handle_bsky(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                              const BrokerDirectory& dir, PqTlsTransport& transport, SecretRedactor& redactor,
                              ClockMsFn wall_clock_ms = {});

BrokerInfraResult handle_mail(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                              const BrokerDirectory& dir, PqTlsTransport& transport, SecretRedactor& redactor,
                              ClockMsFn wall_clock_ms = {});

BrokerInfraResult handle_discord(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, PqTlsTransport& transport, SecretRedactor& redactor);

struct MailHeaders {
    std::string from;
    std::string reply_to;
    std::string subject;
    std::string message_id;
    std::string references;
    std::string date;
};

// Pure-C++ RFC 5322 / RFC 3501 / RFC 5321 helpers used by handle_mail and unit-tested directly.
MailHeaders parse_rfc5322_headers(const std::vector<std::string>& lines);
bool check_imap_tagged_responses(const std::vector<std::string>& resps, std::string& out_error,
                                 int expected_tags = 0);
std::string sanitize_utf8(std::string_view s);
std::string encode_rfc2047_if_non_ascii(std::string_view s, std::size_t first_line_prefix_len = 9u);
std::string decode_rfc2047(std::string_view input);
bool check_smtp_responses(const std::vector<std::string>& resps, std::string& out_error);
bool parse_imap_search_uids(const std::vector<std::string>& resps, std::size_t limit,
                            std::vector<std::string>& out_uids);
std::string build_reply_references(std::string_view orig_references, std::string_view orig_message_id);

}  // namespace nexus::app::broker
