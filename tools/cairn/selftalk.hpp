#pragma once

#include "util.hpp"

#include <functional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cairn {

struct Sentence {
    std::string text;
    int line = 0;
    bool in_open = false;
};

struct Finding {
    std::string cls;
    std::string shape;
    std::string match;
    std::string text;
    int line = 0;
};

std::pair<std::string, std::string> selftalk_installation(const std::string& s);
std::vector<Sentence> selftalk_sentences(const std::string& text);
bool selftalk_standing(const std::string& s);
void selftalk_scan(const std::string& text, std::vector<Finding>& findings, int& claims, int& dated_n);

int run_selftalk(const std::vector<std::string>& args, const std::string& stdin_data,
                 std::ostream& stdout_os, std::ostream& stderr_os,
                 const std::function<void(std::ostream&, const std::string&)>& help_fn);

}  // namespace cairn
