static const char k_run_flags[] = R"SB(  --read <dir>          readable and executable, recursively. Repeatable.
  --write <dir>         readable, writable and executable, recursively. Repeatable.
                        macOS: a unix socket inside it is reachable, unless the
                        environment names an outer wall (NEXUS_WALL_READ and
                        NEXUS_WALL_WRITE, which every grant must then resolve inside):
                        then no unix socket is, as on Linux.
  --deny <dir>          never readable, writable or executable, even inside a --read
                        or --write; a --read or --write inside it is refused. It need
                        not exist. macOS: denied in the profile. Linux cannot take a
                        directory out of a grant, so a --deny inside any grant or
                        system root refuses the start (exit 125). Repeatable.
  --deny-sockets <dir>  no unix socket inside it is reachable, even inside a --write;
                        its files keep their grant. For a directory others share, such
                        as /tmp, where tmux's and the ssh agent's sockets are. It need
                        not exist. Linux reaches no unix socket anyway: nothing to add.
                        Repeatable.
  --net-deny            the network is closed, or the wall refuses to start. Linux: no
                        socket but netlink-route (no TCP, UDP or raw); DNS works only
                        from /etc/hosts. macOS: no outbound IP and no DNS socket.
                        Without it nothing is promised about the network. Linux closes
                        unix sockets with or without it: only a connected stream pair
                        (socketpair) can be made, so /dev/log, NSS sockets, agents and
                        local daemons fail.
  --net-allow <h:port>  under --net-deny, reopen connect to one loopback port. Linux: TCP
                        connect only, on every address with that port; UDP stays closed,
                        and listen, accept and TCP Fast Open are refused on every socket.
                        macOS: TCP and UDP to localhost on that port. Repeatable.
  --gpu                 macOS: open the Metal and IOSurface IOKit clients and the
                        MTLCompiler, CoreMedia videoencoder and videodecoder services.
  --env <name>          pass NAME from the environment, never as an argument. Repeatable. PATH, HOME, LANG, TERM pass without it; unset is refused.
)SB";

static const char k_usage_head[] = R"SB(nova-sandbox: run one command inside a kernel-enforced wall.

  nova-sandbox [--read <dir>]... [--write <dir>]... [--deny <dir>]... [--deny-sockets <dir>]... [--net-deny [--net-allow <host:port>]...] [--gpu] [--env <name>]... -- <cmd> <args...>
  nova-sandbox check
  nova-sandbox probe
  nova-sandbox help [<verb>]

)SB";

static const char k_usage_tail[] = R"SB(
Beyond the system roots, only what you name is reachable. Every path must be absolute,
exist and be a directory. A missing --write names mkdir -p of that path. The command
must lie under a system root, a --read or a --write; it runs with argv[0] exactly as you
give it. cd into a directory the wall grants. A working directory outside the system roots
and every grant is refused (exit 125, not 2): cd <granted dir> or add --read <cwd>.
Before the command starts, and when that directory is refused, stderr gets one line:
WALL grants=none net=open, or WALL with the read and write paths and net=open or net=denied.
If a signal kills the command, nova-sandbox prints command killed by signal N and exits 128+N.
Point HOME and TMPDIR inside a --write. Pass TMPDIR with --env; PATH, HOME, LANG and TERM
are kept, and an unset --env name is refused.
Linux needs Landlock abi 6 (kernel 6.12) or newer, which keeps signals inside the wall;
below it every run is refused. /opt is not a system root there (--read what you need in
it), /dev gives only null, tty, zero, full, random and urandom, and /dev/shm is writable
by name but never listed.

check   says which backend this machine has and whether it works.
probe   proves the wall on this machine by running it.
Run nova-sandbox <verb> -h for a verb's own usage.

Exit: the command's own status; 2 the invocation is malformed (one line on stderr);
125 the wall refused to start on this machine (SANDBOX REFUSED lines on stderr say
why); 126 the command is not executable; 127 it is on no PATH entry.
)SB";

static const char k_check_usage[] = R"SB(nova-sandbox check: say which backend this machine has and whether it works.

  nova-sandbox check

On stdout: CHECK OK backend=<b> abi=<n> net=enforceable|unavailable note=<text> and a line
next: nova-sandbox probe, or CHECK FAILED backend=<b> abi=<n> reason=<text>. It applies nothing to a command.
net=unavailable means --net-deny will be refused here.

Exit: 0 CHECK OK; 1 CHECK FAILED; 2 the invocation is malformed.
)SB";

static const char k_probe_usage[] = R"SB(nova-sandbox probe: prove the wall on this machine by running it.

  nova-sandbox probe

It walls children of this binary in a scratch directory and prints one line per step,
PROBE STEP name=<step> expect=allow|deny got=<what happened>, then PROBE OK or
PROBE FAILED. The steps are listed in the Reference section of cmd/nova-sandbox/README.md.

Exit: 0 PROBE OK; 1 PROBE FAILED; 2 the invocation is malformed.
)SB";
