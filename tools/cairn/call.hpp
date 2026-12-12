#pragma once

#include <map>
#include <ostream>
#include <string>
#include <vector>

namespace cairn {

bool write_corpus(const std::string& root, const std::map<std::string, std::string>& files, std::string& err);

bool handle_note(const std::string& store, const std::string& in_data, std::ostream& out, std::string& err);
bool handle_note_in(const std::string& store, const std::string& session, const std::string& previous,
                    const std::string& in_data, std::ostream& out, std::string& err);

}  // namespace cairn
