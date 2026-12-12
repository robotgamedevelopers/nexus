# Native Mac network entry points. This catches a new socket or discovery site for review.
# link_unit checks where the existing transport actually goes when the server is local.
function(check_native_network rel text result)
    set(${result} "" PARENT_SCOPE)
    # The in-app ssh implementation is mobile-only. The embedded stack is built separately
    # and cmake/tailscale.cmake refuses a Mac application link.
    if(NOT rel MATCHES "^src/.*\\.(c|cc|cpp|h|hpp|m|mm|swift)$" OR
       rel MATCHES "^src/tailscale/" OR rel STREQUAL "src/link/inapp_ssh.cpp")
        return()
    endif()
    if(NOT text MATCHES "socket|getaddrinfo|sendto|sendmsg|connectx|nts_start|DNSService|NSNetService|NWBrowser|nw_browser|nw_connection|SO_BROADCAST|IP_ADD_MEMBERSHIP|IPV6_JOIN_GROUP")
        return()
    endif()
    string(REGEX REPLACE "//[^\n]*" "" native "${text}")
    # Unix domain IPC never leaves the machine. The sign-in gate and its test callback use
    # loopback literals, as does the IPv6 availability check on Windows and Unix.
    string(REGEX REPLACE "socket[ \t\r\n]*\\([ \t\r\n]*AF_UNIX[ \t\r\n]*," "" native "${native}")
    set(expected 0)
    if(rel STREQUAL "src/command.cpp")
        set(expected 2)
    elseif(rel MATCHES "^src/(server/(mock_signin|signin_runner)|signin_gate)\\.cpp$")
        set(expected 1)
    elseif(rel STREQUAL "src/link/bootstrap.cpp")
        # The one getaddrinfo call that resolves an explicit remote ssh destination.
        string(REPLACE "getaddrinfo(name.c_str(), nullptr, &hints, &res)" "" native "${native}")
    endif()
    # Require a first argument so that prose such as "socket (" in an error string does not count.
    string(REGEX MATCHALL "(^|[^a-zA-Z0-9_])socket[ \t\r\n]*\\([ \t\r\n]*[^ \t\r\n\"]" sites "${native}")
    list(LENGTH sites count)
    if(count GREATER expected OR native MATCHES "(getaddrinfo|sendto|sendmsg|connectx)[ \t\r\n]*\\(" OR
       native MATCHES "nts_start|DNSServiceBrowse|DNSServiceRegister|NSNetService|NWBrowser|nw_browser_create|nw_connection_create|SO_BROADCAST|IP_ADD_MEMBERSHIP|IPV6_JOIN_GROUP")
        set(${result} "\n  ${rel}: unreviewed Local Network entry point" PARENT_SCOPE)
    endif()
endfunction()

# Negative controls run on strings. None of these calls is compiled or executed.
foreach(call IN ITEMS "socket(AF_INET, SOCK_DGRAM, 0)" "::socket (\nAF_INET6, SOCK_STREAM, 0)"
        "sendto(fd, bytes, n, flags, addr, size)" "nw_browser_create(params)" "nts_start(&args, err, n)")
    check_native_network("src/planted.cpp" "${call}" problem)
    if(NOT problem)
        message(FATAL_ERROR "privacy_scan missed ${call}")
    endif()
endforeach()
check_native_network("src/ipc.cpp" "socket(AF_UNIX, SOCK_STREAM, 0)" problem)
if(problem)
    message(FATAL_ERROR "privacy_scan rejected local IPC")
endif()
