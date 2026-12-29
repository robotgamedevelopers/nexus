#include "claude_title.h"
#include "harness_name.h"

#include "json.h"

#include <cerrno>
#include <cstdint>
#include <string>
#include <system_error>
#include <utility>
#include <algorithm>
#include <fstream>

#include <filesystem>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::drivers {
namespace {

namespace fs = std::filesystem;

bool safe_component(std::string_view name) {
    // A project folder is the whole working directory, so it can be far longer than a session id.
    if (name.empty() || name.size() > 4096 || name == "." || name == "..") return false;
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool under_projects(const fs::path& projects, const std::string& file, const fs::path& candidate) {
    const std::string root = projects.string();
    const std::string path = candidate.string();
    const std::string prefix = root + "/";
    if (path.size() < prefix.size() || path.compare(0, prefix.size(), prefix) != 0) return false;
    const std::string rest = path.substr(prefix.size());
    const std::string suffix = "/" + file;
    if (!ends_with(rest, suffix) || rest.size() == suffix.size()) return false;
    return safe_component(std::string_view(rest).substr(0, rest.size() - suffix.size()));
}

enum class Found { None, File, Link };

Found classify(const fs::path& path) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    if (ec) return Found::None;
    if (fs::is_symlink(st)) return Found::Link;
    if (fs::is_regular_file(st)) return Found::File;
    return Found::None;
}

std::string locate(const fs::path& projects, std::string_view project_dir, const std::string& file, bool& saw_link) {
    saw_link = false;
    const fs::path named = projects / claude_project_folder(project_dir) / file;
    const Found direct = classify(named);
    if (direct == Found::Link) {
        saw_link = true;
        return {};
    }
    if (direct == Found::File) return named.string();
    std::error_code ec;
    fs::directory_iterator it(projects, ec);
    if (ec) return {};
    for (; it != fs::directory_iterator(); it.increment(ec)) {
        if (ec) break;
        std::error_code dec;
        if (!it->is_directory(dec) || dec) continue;
        const std::string component = it->path().filename().string();
        if (!safe_component(component)) continue;
        const fs::path candidate = it->path() / file;
        const Found kind = classify(candidate);
        if (kind == Found::Link) {
            saw_link = true;
            continue;
        }
        if (kind == Found::File) return candidate.string();
    }
    return {};
}

void take_line(ClaudeTitleState& state, std::string_view line) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.find("-title\"") == std::string_view::npos) return;
    if (line.size() > 65536) return;
    JsonValue doc;
    if (!parse_json(line, doc).is_ok() || !doc.is_object()) return;
    const std::string type = doc.get_str("type").value_or("");
    const char* key = nullptr;
    bool custom = false;
    if (type == "custom-title") {
        key = "customTitle";
        custom = true;
    } else if (type == "ai-title") {
        key = "aiTitle";
    } else {
        return;
    }
    const JsonValue* value = doc.get(key);
    if (value == nullptr || !value->is_string() || value->as_string() == nullptr) return;
    std::string name = collapse_harness_name(*value->as_string());
    if (name.empty()) return;
    if (custom) state.custom = std::move(name);
    else state.ai = std::move(name);
}

void append_u32(std::string& out, std::uint32_t n) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
}

void append_u64(std::string& out, std::uint64_t n) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
}

void append_str(std::string& out, std::string_view text) {
    append_u32(out, static_cast<std::uint32_t>(text.size()));
    out.append(text.data(), text.size());
}

bool read_u32(std::string_view& in, std::uint32_t& n) {
    if (in.size() < 4) return false;
    n = 0;
    for (int i = 0; i < 4; ++i) n |= static_cast<std::uint32_t>(static_cast<unsigned char>(in[static_cast<std::size_t>(i)])) << (8 * i);
    in.remove_prefix(4);
    return true;
}

bool read_u64(std::string_view& in, std::uint64_t& n) {
    if (in.size() < 8) return false;
    n = 0;
    for (int i = 0; i < 8; ++i) n |= static_cast<std::uint64_t>(static_cast<unsigned char>(in[static_cast<std::size_t>(i)])) << (8 * i);
    in.remove_prefix(8);
    return true;
}

bool read_str(std::string_view& in, std::string& text) {
    std::uint32_t n = 0;
    if (!read_u32(in, n) || in.size() < n) return false;
    text.assign(in.data(), n);
    in.remove_prefix(n);
    return true;
}

#if !defined(_WIN32)
struct File {
    int fd = -1;
    ~File() {
        if (fd >= 0) ::close(fd);
    }
};

ClaudeTitleResult::Code read_from(const std::string& path, std::uint64_t off, std::uint64_t cap, std::string& bytes) {
    File file;
    do {
        file.fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    } while (file.fd < 0 && errno == EINTR);
    if (file.fd < 0) {
        if (errno == ELOOP) return ClaudeTitleResult::Code::Refused;
        if (errno == ENOENT) return ClaudeTitleResult::Code::Absent;
        return ClaudeTitleResult::Code::Refused;
    }
    struct stat st {};
    if (::fstat(file.fd, &st) != 0) return ClaudeTitleResult::Code::Refused;
    if (!S_ISREG(st.st_mode)) return ClaudeTitleResult::Code::Refused;
    if (st.st_size < 0) return ClaudeTitleResult::Code::Refused;
    const auto size = static_cast<std::uint64_t>(st.st_size);
    const std::uint64_t limit = cap == 0 ? kClaudeTitleChunk : cap;
    if (size <= off) return ClaudeTitleResult::Code::Ready;
    const auto remain = size - off;
    const auto want = remain < limit ? remain : limit;
    bytes.resize(static_cast<std::size_t>(want));
    std::size_t got = 0;
    while (got < bytes.size()) {
        const auto pos = static_cast<off_t>(off + got);
        const std::size_t piece = std::min(bytes.size() - got, static_cast<std::size_t>(kClaudeTitleChunk));
        const ssize_t n = ::pread(file.fd, bytes.data() + got, piece, pos);
        if (n < 0) {
            if (errno == EINTR) continue;
            return ClaudeTitleResult::Code::Refused;
        }
        if (n == 0) break;
        got += static_cast<std::size_t>(n);
    }
    bytes.resize(got);
    if (got != static_cast<std::size_t>(want)) return ClaudeTitleResult::Code::Failed;
    return size > off + static_cast<std::uint64_t>(got) ? ClaudeTitleResult::Code::More
                                                         : ClaudeTitleResult::Code::Ready;
}
#else
ClaudeTitleResult::Code read_from(const std::string& path, std::uint64_t off, std::uint64_t cap, std::string& bytes) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    if (ec) return ClaudeTitleResult::Code::Absent;
    if (fs::is_symlink(st)) return ClaudeTitleResult::Code::Refused;
    if (!fs::is_regular_file(st)) return ClaudeTitleResult::Code::Absent;
    const auto size = static_cast<std::uint64_t>(fs::file_size(path, ec));
    if (ec) return ClaudeTitleResult::Code::Refused;
    const std::uint64_t limit = cap == 0 ? kClaudeTitleChunk : cap;
    if (size <= off) return ClaudeTitleResult::Code::Ready;
    const auto remain = size - off;
    const auto want = remain < limit ? remain : limit;
    std::ifstream in(path, std::ios::binary);
    if (!in) return ClaudeTitleResult::Code::Absent;
    in.seekg(static_cast<std::streamoff>(off));
    bytes.resize(static_cast<std::size_t>(want));
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(in.gcount()));
    if (bytes.size() != static_cast<std::size_t>(want)) return ClaudeTitleResult::Code::Failed;
    return size > off + static_cast<std::uint64_t>(bytes.size()) ? ClaudeTitleResult::Code::More
                                                                 : ClaudeTitleResult::Code::Ready;
}
#endif

}  // namespace

void take_claude_title_bytes(ClaudeTitleState& state, std::string_view bytes, std::string& say) {
    say.clear();
    std::size_t start = 0;
    while (start < bytes.size()) {
        const auto nl = bytes.find('\n', start);
        if (nl == std::string_view::npos) break;
        take_line(state, bytes.substr(start, nl - start));
        start = nl + 1;
    }
    if (start == 0 && bytes.size() >= 65536) state.off += static_cast<std::uint64_t>(bytes.size());
    else state.off += static_cast<std::uint64_t>(start);
    const std::string name = !state.custom.empty() ? state.custom : state.ai;
    if (name.empty() || name == state.said) return;
    state.said = name;
    say = name;
}

ClaudeTitleResult read_claude_session_title(const ClaudeTitleRequest& request) {
    ClaudeTitleResult out;
    out.state = request.state;
    if (request.account_home.empty() || !claude_session_id_ok(request.state.session)) {
        out.code = ClaudeTitleResult::Code::Refused;
        return out;
    }
    const std::string file = request.state.session + ".jsonl";
    const fs::path projects = fs::path(request.account_home) / ".claude" / "projects";
    std::string path = request.state.path;
    if (!path.empty() && (!under_projects(projects, file, path) || classify(path) != Found::File)) path.clear();
    bool saw_link = false;
    if (path.empty()) path = locate(projects, request.project_dir, file, saw_link);
    if (path.empty()) {
        out.code = saw_link ? ClaudeTitleResult::Code::Refused : ClaudeTitleResult::Code::Absent;
        return out;
    }
    std::string bytes;
    const ClaudeTitleResult::Code code = read_from(path, request.state.off, request.cap, bytes);
    out.code = code;
    if (code != ClaudeTitleResult::Code::Ready && code != ClaudeTitleResult::Code::More) return out;
    out.state.path = path;
    const std::string said_before = out.state.said;
    take_claude_title_bytes(out.state, bytes, out.say);
    // Said, and said again, only when the file has been read. A later piece keeps the name it reached and does not
    // say it, so a read that starts over does not step the stored name back through older ones.
    if (code != ClaudeTitleResult::Code::Ready) {
        out.say.clear();
        out.state.said = std::move(said_before);
    }
    return out;
}

std::string encode_claude_title_result(const ClaudeTitleResult& result) {
    std::string out;
    out.push_back(static_cast<char>(result.code));
    if (result.code != ClaudeTitleResult::Code::Ready && result.code != ClaudeTitleResult::Code::More) return out;
    append_u64(out, result.state.off);
    append_str(out, result.state.session);
    append_str(out, result.state.path);
    append_str(out, result.state.custom);
    append_str(out, result.state.ai);
    append_str(out, result.state.said);
    append_str(out, result.say);
    return out;
}

ClaudeTitleResult decode_claude_title_result(std::string_view bytes) {
    ClaudeTitleResult out;
    if (bytes.empty()) return out;
    const auto code = static_cast<ClaudeTitleResult::Code>(bytes.front());
    out.code = code;
    if (code != ClaudeTitleResult::Code::Ready && code != ClaudeTitleResult::Code::More) {
        if (bytes.size() != 1) out.code = ClaudeTitleResult::Code::Failed;
        return out;
    }
    bytes.remove_prefix(1);
    if (!read_u64(bytes, out.state.off) || !read_str(bytes, out.state.session) || !read_str(bytes, out.state.path) ||
        !read_str(bytes, out.state.custom) || !read_str(bytes, out.state.ai) || !read_str(bytes, out.state.said) ||
        !read_str(bytes, out.say) || !bytes.empty()) {
        return ClaudeTitleResult{};
    }
    return out;
}

}  // namespace nexus::app::drivers
