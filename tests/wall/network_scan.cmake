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
    if(NOT text MATCHES "socket|getaddrinfo|sendto|sendmsg|connect|URLSession|CFStream|CFReadStream|CFWriteStream|nts_start|DNSService|NSNetService|NWBrowser|nw_browser|nw_connection|SO_BROADCAST|IP_ADD_MEMBERSHIP|IPV6_JOIN_GROUP")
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
    # A caller can connect an existing descriptor without creating a socket here.
    # Distinguish the window's LinkPort method from the POSIX call. Count the existing
    # Unix-domain calls separately from the sign-in replay's two loopback calls.
    set(expected_connects 0)
    if(rel MATCHES "^src/frame_host\\.(h|cpp)$")
        string(REPLACE "connect(LinkPort* port, const std::string& serverHost)" "" native "${native}")
    elseif(rel MATCHES "^src/main(_ios|_android)?\\.cpp$")
        string(REPLACE "a.host.connect(a.link.get(), server)" "" native "${native}")
        string(REPLACE "a.host.connect(a.link.get(), serverHost)" "" native "${native}")
    elseif(rel MATCHES "^src/(desktop_notify|overlay_toggle|server/(bus_listener|handover|install|server|signin_open|supervision))\\.cpp$")
        set(expected_connects 1)
    elseif(rel STREQUAL "src/server/signin_runner.cpp")
        set(expected_connects 2)
    endif()
    string(REGEX MATCHALL "(^|[^a-zA-Z0-9_])connect[ \t\r\n]*\\(" connects "${native}")
    list(LENGTH connects connect_count)
    if(count GREATER expected OR connect_count GREATER expected_connects OR
       native MATCHES "URLSession|CFStream|CFReadStream|CFWriteStream" OR
       native MATCHES "(getaddrinfo|sendto|sendmsg|connectx)[ \t\r\n]*\\(" OR
       native MATCHES "nts_start|DNSServiceBrowse|DNSServiceRegister|NSNetService|NWBrowser|nw_browser_create|nw_connection_create|SO_BROADCAST|IP_ADD_MEMBERSHIP|IPV6_JOIN_GROUP")
        set(${result} "\n  ${rel}: unreviewed Local Network entry point" PARENT_SCOPE)
    endif()
endfunction()

# Negative controls run on strings. None of these calls is compiled or executed.
foreach(call IN ITEMS "socket(AF_INET, SOCK_DGRAM, 0)" "::socket (\nAF_INET6, SOCK_STREAM, 0)"
        "connect(fd, addr, size)" "::connect (addr, fd, length)" "[NSURLSession sharedSession]"
        "URLSession.shared.dataTask(with: url)" "CFStreamCreatePairWithSocketToHost(a, b, c, d, e)"
        "sendto(fd, bytes, n, flags, addr, size)" "nw_browser_create(params)" "nts_start(&args, err, n)")
    check_native_network("src/planted.cpp" "${call}" problem)
    if(NOT problem)
        message(FATAL_ERROR "privacy_scan missed ${call}")
    endif()
endforeach()
check_native_network("src/server/server.cpp" "connect(fd, addr, size)\n::connect(other, peer, length)" problem)
if(NOT problem)
    message(FATAL_ERROR "privacy_scan missed a second connect in a reviewed file")
endif()
check_native_network("src/ipc.cpp" "socket(AF_UNIX, SOCK_STREAM, 0)" problem)
if(problem)
    message(FATAL_ERROR "privacy_scan rejected local IPC")
endif()
