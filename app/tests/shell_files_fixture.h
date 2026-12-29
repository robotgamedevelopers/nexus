// What the shell_files tests share: files beneath the test's own working directory.
#pragma once

#include "core/tests/check.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#if !defined(_WIN32)
#include <sys/stat.h>

namespace shell_files {

namespace fs = std::filesystem;

inline fs::path fresh(const std::string& name) {
    const fs::path dir = fs::current_path() / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return fs::canonical(dir);
}

inline void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}

// Every name beneath `dir`, with its kind, mode and content.
inline std::map<std::string, std::string> picture(const fs::path& dir) {
    std::map<std::string, std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(dir)) {
        struct stat st{};
        ::lstat(e.path().c_str(), &st);
        std::ostringstream text;
        text << std::oct << st.st_mode << " ";
        if (S_ISLNK(st.st_mode)) text << fs::read_symlink(e.path()).string();
        if (S_ISREG(st.st_mode)) text << std::ifstream(e.path(), std::ios::binary).rdbuf();
        out[e.path().lexically_relative(dir).string()] = text.str();
    }
    return out;
}

// A project with everything the server protects in one.
inline fs::path project_at(const fs::path& p) {
    put(p / ".git" / "config", "[core]\n");
    put(p / ".git" / "hooks" / "pre-commit", "#!/bin/sh\nexit 0\n");
    ::chmod((p / ".git" / "hooks" / "pre-commit").c_str(), 0755);
    put(p / ".git" / "hooks" / "deep" / "er" / "x", "x");
    fs::create_symlink("pre-commit", p / ".git" / "hooks" / "also");
    put(p / ".mcp.json", "{}");
    put(p / "work.txt", "the AI's");
    return p;
}

}  // namespace shell_files
#endif
