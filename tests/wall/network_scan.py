"""Check native network entry points and the Mac bootstrap wiring without opening a socket."""

import re
import sys
from pathlib import Path


# Match literals and comments together so a URL or escaped quote cannot hide the rest
# of a line. Leave a placeholder for a string, including a C++ raw string.
TRIVIA = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"(?P<tag>[^()\s\\]{0,16})\(.*?\)(?P=tag)"'
    r'|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])\'',
    re.DOTALL,
)


def code(text):
    return TRIVIA.sub(lambda m: " " if m[0].startswith("/") else '""', text)


# One lookup on the explicit remote path. Its position after both early returns
# matters as much as its arguments. Never exempt a second copy of this statement.
LOOKUP = "getaddrinfo(name.c_str(),nullptr,&hints,&res)"
LOOKUP_SITE = "addrinfo*res=nullptr;constintrc=" + LOOKUP + ";if(rc!=0||res==nullptr)"
ROUTE = (
    "link::ClientLink::Optionsoptions;"
    "conststd::stringcommand=serverCommand!=nullptr?serverCommand:clientConfig().serverCommand;"
    "if(std::stringwhy;!link::desktopBootstrap(server,defaultServer,NEXUS_MACOS,command,"
    "&options.bootstrap,&why))"
)


def wiring_problem(rel, compact):
    if rel == "src/main.cpp":
        if not (compact.count(ROUTE) == 1
                and compact.count("defaultServer=!clientConfig().serverSet;") == 1
                and compact.count("a.host.localServer=options.bootstrap.local;") == 1
                and compact.count("if(options.bootstrap.local&&command.empty())") == 1
                and compact.count("options.bootstrap") == 4
                and compact.count("a.link=std::make_unique<link::ClientPort>(std::move(options));") == 1):
            return "Mac local route must reach the desktop bootstrap, upload and client link"
    if rel == "src/link/bootstrap.cpp":
        start = compact.find("boolresolveHost(")
        local = compact.find("if(b.local){*ip=kLocalAddress;returntrue;}", start)
        preset = compact.find("if(!preset.empty()){*ip=preset;returntrue;}", start)
        lookup = compact.find(LOOKUP_SITE)
        if not (0 <= start < local < preset < lookup and compact.count("getaddrinfo") == 1):
            return "expected one remote lookup after local and preset resolution"
    return ""


NETWORK = re.compile(
    r"\b(?:DNSService\w*|nw_(?:listener|endpoint|connection|browser)_\w*create\w*"
    r"|NW(?:Browser|Connection|Listener|Endpoint)\w*|NSNetService\w*|NSURLConnection\w*"
    r"|(?:NS)?URLSession\w*|getStreamsToHost\w*|gethostbyname\w*|CF(?:ReadStream|WriteStream|Stream|Socket|Host)\w*"
    r"|SO_BROADCAST|IP_ADD_MEMBERSHIP|IPV6_JOIN_GROUP|nts_start|sendto|sendmsg|connectx|getaddrinfo)\b"
)
# Unix-domain IPC and the sign-in replay's two loopback calls. A new site in an
# already reviewed file still requires review.
IPC = {"desktop_notify.cpp", "overlay_toggle.cpp", "server/bus_listener.cpp", "server/handover.cpp",
       "server/install.cpp", "server/server.cpp", "server/signin_open.cpp", "server/supervision.cpp"}
SOCKETS = {"command.cpp": 2, "server/mock_signin.cpp": 1, "server/signin_runner.cpp": 1, "signin_gate.cpp": 1}


def problem(rel, text):
    native = code(text)
    if rel in ("src/main.cpp", "src/link/bootstrap.cpp"):
        issue = wiring_problem(rel, re.sub(r"\s+", "", native))
        if issue:
            return issue
    if rel == "src/link/bootstrap.cpp":
        native = re.sub(r"\bgetaddrinfo\b", "", native, count=1)
    hit = NETWORK.search(native)
    if hit:
        return hit[0]
    path = rel[len("src/"):]
    if "socket" in native and len(re.findall(r"\bsocket\s*\(\s*(?!\s|AF_UNIX\b)", native)) > SOCKETS.get(path, 0):
        return "socket"
    # FrameHost::connect attaches a LinkPort. A member call on some other object
    # is not the system function either. Count ::connect even when taken by address.
    if path in ("frame_host.cpp", "frame_host.h"):
        native = native.replace("connect(LinkPort* port, const std::string& serverHost)", "", 1)
    if "connect" not in native:
        return ""
    native = re.sub(r"(\.|->)\s+connect\b", r"\1connect", native)
    connects = re.findall(r"::\s*connect\b|(?<![.>])\bconnect\s*\(", native)
    if len(connects) > (2 if path == "server/signin_runner.cpp" else int(path in IPC)):
        return "connect"
    return ""


def controls(root):
    for call in (
        "socket(AF_INET, SOCK_DGRAM, 0)", "::socket (\nAF_INET6, SOCK_STREAM, 0)",
        "connect(fd, addr, size)", "auto fn = &::connect;", "auto fn = ::connect;",
        "[NSURLSession sharedSession]", "URLSession.shared.dataTask(with: url)", "NSURLConnection()",
        "CFStreamCreatePairWithSocketToHost(a, b, c, d, e)", "getStreamsToHost:host",
        "gethostbyname(name)", "CFSocketCreate(a)", "CFHostCreateWithName(a)",
        "sendto(fd, bytes, n, flags, addr, size)", "nts_start(&args, err, n)",
        "DNSServiceResolve(args)", "DNSServiceGetAddrInfo(args)", "DNSServiceQueryRecord(args)",
        "nw_browser_create(params)", "nw_listener_create_with_port(p)", "nw_endpoint_create_host(h, s)",
        "nw_connection_create(e, p)", "NWConnection()", "NWListener()", "NWEndpoint.hostPort(x)",
        'auto url = "https://server"; connect(fd, peer, size);',
        r'auto text = "say \"//\""; ::connect(fd, peer, n);',
        'auto raw = R"t("//")t"; DNSServiceResolve(args);',
    ):
        if not problem("src/planted.mm", call):
            raise SystemExit("privacy_scan missed " + call)
    if problem("src/ipc.cpp", 'socket(AF_UNIX, SOCK_STREAM, 0); view.connect(port); p -> connect(); '
               '/* CFHost */ "connect(fd, peer, n)" // DNSServiceResolve()'):
        raise SystemExit("privacy_scan rejected local IPC, a member call, a comment or a literal")
    for rel, before, after in (
        ("src/server/server.cpp", "connect(fd,", "connect(other, peer, size); connect(fd,"),
        ("src/link/bootstrap.cpp", "const int rc = getaddrinfo", LOOKUP + "; const int rc = getaddrinfo"),
        ("src/link/bootstrap.cpp", "*ip = kLocalAddress;", "*ip = remote;"),
        ("src/link/bootstrap.cpp", "const int rc = getaddrinfo", "unrelated(); const int rc = getaddrinfo"),
        ("src/main.cpp", "NEXUS_MACOS, command", "false, command"),
        ("src/main.cpp", "a.host.localServer = options.bootstrap.local;", "options.bootstrap.local = false;"),
        ("src/main.cpp", "&options.bootstrap, &why", "&unused, &why"),
        ("src/main.cpp", "a.host.localServer =", "options.bootstrap.local = false; a.host.localServer ="),
    ):
        original = (root / rel).read_text(encoding="utf-8")
        if before not in original or not problem(rel, original.replace(before, after, 1)):
            raise SystemExit("privacy_scan missed the planted change to " + before)


def main(root):
    controls(root)
    failures = []
    for path in sorted((root / "src").rglob("*")):
        if path.suffix not in {".c", ".cc", ".cpp", ".h", ".hpp", ".m", ".mm", ".swift"}:
            continue
        rel = path.relative_to(root).as_posix()
        # The embedded stack has a separate Darwin link guard. In-app SSH is mobile-only.
        if rel.startswith("src/tailscale/") or rel == "src/link/inapp_ssh.cpp":
            continue
        issue = problem(rel, path.read_text(encoding="utf-8"))
        if issue:
            failures.append(f"{rel}: unreviewed Local Network entry point: {issue}")
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    main(Path(sys.argv[1]))
