// Reads a JSON text where it lies: whether it is one, and where a value of it is, as a view into the caller's buffer.
// For a file that holds a login: a parser that builds values would leave copies of the tokens in freed memory, which
// nothing could wipe; the caller's one buffer it can (wipeBytes).
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string_view>

namespace nexus::app::signin::peek {

// The text's one value, without the blanks around it; nothing when it is not whole, valid JSON (at most 64 deep).
std::optional<std::string_view> document(std::string_view text);
// Each member of the object `value` lies as, in order: its key's bytes between the quotes, as written, and its value.
// False when `value` is no object.
bool members(std::string_view value, const std::function<void(std::string_view key, std::string_view member)>& each);
// The member `key` of an object: the last one of that name, as Python's reader takes it. Nothing when there is none.
std::optional<std::string_view> member(std::string_view value, std::string_view key);
// A string's bytes between its quotes, when it is a string with no escape in it.
std::optional<std::string_view> plain_string(std::optional<std::string_view> value);
// Whether the value is a string of at least one byte.
bool some_string(std::optional<std::string_view> value);
bool is_text(std::optional<std::string_view> value, std::string_view text);

}  // namespace nexus::app::signin::peek
