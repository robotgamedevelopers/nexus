// nexus application: SMTP AUTH CRAM-MD5 (RFC 2195) for nexus_mail, the first of the mechanisms v1.0.80's smtplib
// tried (CRAM-MD5, PLAIN, LOGIN). The key (the password) and every buffer derived from it are wiped.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "nexus/vault/types.h"

namespace nexus::app::outbound {

// MD5 (RFC 1321), for HMAC-MD5 only.
void md5(const std::uint8_t* data, std::size_t size, std::uint8_t out[16]);

// HMAC-MD5 (RFC 2104) of `challenge` under `key`, as 32 lowercase hex digits.
std::string hmac_md5_hex(const vault::SecretBytes& key, std::string_view challenge);

}  // namespace nexus::app::outbound
