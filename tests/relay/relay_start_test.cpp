// No Windows process, clock or pipes. Observe the Win32 calls of the same helper that launches wsl.exe.
#include <cstddef>
#include <cstdio>
#include <vector>

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #cond); ++failures; } } while (0)

using DWORD = unsigned;
using SIZE_T = std::size_t;
using HANDLE = bool*;  // points to the handle's inherit bit
using LPPROC_THREAD_ATTRIBUTE_LIST = unsigned char*;
constexpr DWORD TRUE = 1, ERROR_SUCCESS = 0, HANDLE_FLAG_INHERIT = 1, STARTF_USESTDHANDLES = 2;
constexpr DWORD PROC_THREAD_ATTRIBUTE_HANDLE_LIST = 3, CREATE_NO_WINDOW = 4, EXTENDED_STARTUPINFO_PRESENT = 8;
struct STARTUPINFOW {
    DWORD cb, dwFlags;
    HANDLE hStdInput, hStdOutput, hStdError;
};
struct STARTUPINFOEXW {
    STARTUPINFOW StartupInfo;
    LPPROC_THREAD_ATTRIBUTE_LIST lpAttributeList;
};
struct PROCESS_INFORMATION {};

enum class Fault { None, In, Out, Err, Size, Init, Update, Spawn };
struct Launch {
    Fault fault = Fault::None;
    bool in = false, out = false, err = false, otherWriter = true;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    HANDLE* handles = nullptr;
    SIZE_T count = 0;
    int created = 0, deleted = 0;
    DWORD error = 91;
} launch;

DWORD GetLastError() { return launch.error; }

bool SetHandleInformation(HANDLE h, DWORD mask, DWORD bits) {
    CHECK(mask == HANDLE_FLAG_INHERIT && bits == HANDLE_FLAG_INHERIT);
    CHECK(h == &launch.in || h == &launch.out || h == &launch.err);
    if (launch.fault == (h == &launch.in ? Fault::In : h == &launch.out ? Fault::Out : Fault::Err)) return false;
    *h = true;
    return true;
}

bool InitializeProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST list, DWORD count, DWORD flags, SIZE_T* size) {
    CHECK(count == 1 && flags == 0);
    if (!list) {
        if (launch.fault != Fault::Size) *size = 64;
        return false;
    }
    CHECK(*size == 64);
    launch.list = list;
    return launch.fault != Fault::Init;
}

bool UpdateProcThreadAttribute(LPPROC_THREAD_ATTRIBUTE_LIST list, DWORD flags, DWORD kind, void* value,
                               SIZE_T bytes, void*, void*) {
    CHECK(list == launch.list && flags == 0 && kind == PROC_THREAD_ATTRIBUTE_HANDLE_LIST);
    CHECK(bytes == 3 * sizeof(HANDLE));
    launch.handles = static_cast<HANDLE*>(value);
    launch.count = bytes / sizeof(HANDLE);
    return launch.fault != Fault::Update;
}

void DeleteProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST list) {
    CHECK(list == launch.list);
    ++launch.deleted;
    launch.error = 92;
}

bool CreateProcessW(const wchar_t*, wchar_t*, void*, void*, DWORD inherit, DWORD flags, void*, void*,
                    STARTUPINFOW* si, PROCESS_INFORMATION*) {
    ++launch.created;
    CHECK(launch.deleted == 0);
    CHECK(si->dwFlags == STARTF_USESTDHANDLES);
    CHECK(si->hStdInput == &launch.in && si->hStdOutput == &launch.out && si->hStdError == &launch.err);
    CHECK(flags & CREATE_NO_WINDOW);
    std::vector<HANDLE> inherited;
    if (inherit && (flags & EXTENDED_STARTUPINFO_PRESENT) && si->cb == sizeof(STARTUPINFOEXW) &&
            reinterpret_cast<STARTUPINFOEXW*>(si)->lpAttributeList == launch.list && launch.handles) {
        for (SIZE_T i = 0; i < launch.count; ++i) {
            if (*launch.handles[i]) inherited.push_back(launch.handles[i]);
        }
    } else if (inherit) {
        // Without a list the other child's pipe stays open in wsl.exe.
        for (HANDLE h : {&launch.in, &launch.out, &launch.err, &launch.otherWriter})
            if (*h) inherited.push_back(h);
    }
    CHECK((inherited == std::vector<HANDLE>{&launch.in, &launch.out, &launch.err}));
    return launch.fault != Fault::Spawn;
}
} // namespace

#include "relay/relay_start_win.h"

int main() {
    for (Fault fault : {Fault::None, Fault::In, Fault::Out, Fault::Err, Fault::Size, Fault::Init, Fault::Update,
                        Fault::Spawn}) {
        launch = {};
        launch.fault = fault;
        PROCESS_INFORMATION info{};
        wchar_t line[] = L"wsl.exe -e relay";
        const DWORD error = nexus::relay::startRelayProcess(L"wsl.exe", line, &launch.in, &launch.out, &launch.err,
                                                           &info);
        CHECK(error == (fault == Fault::None ? ERROR_SUCCESS : 91u));
        CHECK(launch.created == (fault == Fault::None || fault == Fault::Spawn ? 1 : 0));
        CHECK(launch.deleted == (fault == Fault::None || fault == Fault::Spawn || fault == Fault::Update ? 1 : 0));
        CHECK(launch.otherWriter);
    }
    return failures ? 1 : 0;
}
