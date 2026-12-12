// Included after windows.h in relay_port_win.cpp and after the Win32 doubles in relay_start_test.cpp.
#pragma once

#include <vector>

namespace nexus::relay {

// A simultaneous child launch (for example the restart handoff) may have other inheritable handles open.
// Giving wsl.exe even one extra write end can keep that child's reader from ever receiving EOF.
// Return the Win32 error before cleaning up the list, which can change the thread's last error.
inline DWORD startRelayProcess(const wchar_t* program, wchar_t* line, HANDLE childIn, HANDLE childOut,
                               HANDLE childErr, PROCESS_INFORMATION* info) {
    HANDLE handles[] = {childIn, childOut, childErr};
    for (HANDLE h : handles) {
        if (!SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) return GetLastError();
    }

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (size == 0) return GetLastError();
    std::vector<unsigned char> storage(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return GetLastError();

    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof start;
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = childIn;
    start.StartupInfo.hStdOutput = childOut;
    start.StartupInfo.hStdError = childErr;
    start.lpAttributeList = list;
    const bool made = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
            sizeof handles, nullptr, nullptr) &&
        CreateProcessW(program, line, nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
            nullptr, nullptr, &start.StartupInfo, info);
    const DWORD error = made ? ERROR_SUCCESS : GetLastError();
    DeleteProcThreadAttributeList(list);
    return error;
}

} // namespace nexus::relay
