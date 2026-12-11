/* nexus-reaper (Linux): the small program a session's CLI runs under. libnexus carries it as bytes and runs it from a
 * sealed memfd, so a host ships one file. See proc_tree.h for the threat model this program answers.
 *
 *   nexus-reaper <host pid> <cwd or ""> <n> <keep fd>... -- <cli argv...>     (environment: the CLI's)
 *
 * Its own image is small (oom badness follows resident size, so a fork of a large host would be the OOM killer's
 * pick as often as the host; this is not a fork of it). It marks itself child subreaper and not dumpable, closes every
 * descriptor it was not asked to keep, starts the CLI in a session of its own under a seccomp filter, and when the CLI
 * exits, it is told to stop (SIGTERM) or the host dies, it kills every descendant it has until none is left. Exit
 * status: the CLI's, 128 + signal when the CLI was killed by one; 124 a guard could not be set; 125 the host died
 * before it began; 126 fork or chdir failed; 127 exec failed. */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <linux/sockios.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
#ifndef SYS_close_range
#define SYS_close_range 436
#endif
#ifndef SYS_io_uring_setup
#define SYS_io_uring_setup 425
#define SYS_io_uring_enter 426
#define SYS_io_uring_register 427
#endif
#ifndef F_SETSIG
#define F_SETSIG 10
#endif
#ifndef F_SETOWN_EX
#define F_SETOWN_EX 15
#endif

static volatile sig_atomic_t g_term = 0;
static void on_term(int sig) {
    (void)sig;
    g_term = 1;
}

static void nap_ms(long ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* ---- the seccomp filter: a small assembler with labels, so no jump offset is counted by hand ---- */

enum { L_NONE = -1, L_ALLOW, L_EPERM, L_ENOSYS, L_KILL, L_KILLCALL, L_TO_REAPER, L_SELF_ARG0, L_PRIO, L_IOPRIO,
       L_SETPGID, L_FCNTL, L_IOCTL, L_COUNT };

struct ins {
    struct sock_filter f;
    int jt, jf; /* labels, or L_NONE for "the next instruction" (a conditional jump) */
    int jump;   /* 1: f is a conditional jump whose jt/jf are labels */
};

static struct ins g_prog[160];
static int g_n = 0;
static int g_label_at[L_COUNT];

static void stmt(uint16_t code, uint32_t k) {
    g_prog[g_n].f = (struct sock_filter)BPF_STMT(code, k);
    g_prog[g_n].jump = 0;
    ++g_n;
}
static void jmp(uint16_t code, uint32_t k, int jt, int jf) {
    g_prog[g_n].f = (struct sock_filter)BPF_JUMP(code, k, 0, 0);
    g_prog[g_n].jt = jt;
    g_prog[g_n].jf = jf;
    g_prog[g_n].jump = 1;
    ++g_n;
}
static void label(int l) { g_label_at[l] = g_n; }
static void ld_nr(void) { stmt(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)); }
/* The low word of an argument (little endian): every argument tested here is an int or unsigned int in the kernel,
 * which reads only these 32 bits. */
static void ld_arg(int i) { stmt(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[i])); }
static void if_eq(uint32_t k, int to) { jmp(BPF_JMP | BPF_JEQ | BPF_K, k, to, L_NONE); }
static void if_ne(uint32_t k, int to) { jmp(BPF_JMP | BPF_JEQ | BPF_K, k, L_NONE, to); }
static void ret(uint32_t v) { stmt(BPF_RET | BPF_K, v); }

static int resolve(struct sock_filter* out) {
    for (int i = 0; i < g_n; ++i) {
        out[i] = g_prog[i].f;
        if (!g_prog[i].jump) continue;
        int t[2] = {g_prog[i].jt, g_prog[i].jf};
        int off[2];
        for (int k = 0; k < 2; ++k) {
            const int at = t[k] == L_NONE ? i + 1 : g_label_at[t[k]];
            off[k] = at - (i + 1);
            if (off[k] < 0 || off[k] > 255) return -1; /* classic BPF jumps forward only, by at most 255 */
        }
        out[i].jt = (uint8_t)off[0];
        out[i].jf = (uint8_t)off[1];
    }
    return g_n;
}

#if defined(__x86_64__)
#define NXE_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define NXE_AUDIT_ARCH AUDIT_ARCH_AARCH64
#endif

/* The rules, route by route (proc_tree.h lists every route and its guard). */
static int install_tree_guard(pid_t reaper) {
#if defined(NXE_AUDIT_ARCH)
    const uint32_t r = (uint32_t)reaper, neg_r = (uint32_t)-reaper;
    const uint32_t kEperm = SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA);
    const uint32_t kEnosys = SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA);
    for (int i = 0; i < L_COUNT; ++i) g_label_at[i] = -1;
    g_n = 0;

    stmt(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, arch));
    if_ne(NXE_AUDIT_ARCH, L_KILL);
    ld_nr();
#if defined(__x86_64__)
    jmp(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, L_KILL, L_NONE); /* x32 numbers: refused outright */
#endif
    /* signals by pid */
    if_eq(__NR_kill, L_KILLCALL);
    if_eq(__NR_tkill, L_TO_REAPER);
    if_eq(__NR_tgkill, L_TO_REAPER);
    if_eq(__NR_rt_sigqueueinfo, L_TO_REAPER);
    if_eq(__NR_rt_tgsigqueueinfo, L_TO_REAPER);
    if_eq(SYS_pidfd_open, L_ENOSYS);
    if_eq(SYS_pidfd_send_signal, L_ENOSYS);
    /* signals by file ownership (SIGIO / SIGURG) and by terminal */
    if_eq(__NR_fcntl, L_FCNTL);
    if_eq(__NR_ioctl, L_IOCTL);
    if_eq(__NR_setpgid, L_SETPGID);
    /* slowing and starving: only the caller itself */
    if_eq(__NR_prlimit64, L_SELF_ARG0);
    if_eq(__NR_sched_setscheduler, L_SELF_ARG0);
    if_eq(__NR_sched_setparam, L_SELF_ARG0);
    if_eq(__NR_sched_setattr, L_SELF_ARG0);
    if_eq(__NR_sched_setaffinity, L_SELF_ARG0);
    if_eq(__NR_setpriority, L_PRIO);
    if_eq(__NR_ioprio_set, L_IOPRIO);
    /* another process's memory, tracing, and calls that run work the filter cannot see */
    if_eq(__NR_process_vm_readv, L_EPERM);
    if_eq(__NR_process_vm_writev, L_EPERM);
    if_eq(__NR_ptrace, L_EPERM);
    if_eq(SYS_io_uring_setup, L_ENOSYS);
    if_eq(SYS_io_uring_enter, L_ENOSYS);
    if_eq(SYS_io_uring_register, L_ENOSYS);
    if_eq(__NR_perf_event_open, L_ENOSYS);
    ret(SECCOMP_RET_ALLOW);

    label(L_KILLCALL); /* kill(pid): not the reaper, its group, nor every process (-1) */
    ld_arg(0);
    if_eq(r, L_EPERM);
    if_eq(neg_r, L_EPERM);
    if_eq(0xffffffffu, L_EPERM);
    ret(SECCOMP_RET_ALLOW);

    label(L_TO_REAPER); /* tkill(tid), tgkill(tgid), rt_sigqueueinfo(tgid), rt_tgsigqueueinfo(tgid) */
    ld_arg(0);
    if_eq(r, L_EPERM);
    ret(SECCOMP_RET_ALLOW);

    label(L_SELF_ARG0); /* pid 0, the caller: nothing else */
    ld_arg(0);
    if_eq(0, L_ALLOW);
    ret(kEperm);

    label(L_PRIO); /* setpriority(which, who): who 0 and which PRIO_PROCESS or PRIO_PGRP (the caller's own group) */
    ld_arg(1);
    if_ne(0, L_EPERM);
    ld_arg(0);
    if_eq(PRIO_PROCESS, L_ALLOW);
    if_eq(PRIO_PGRP, L_ALLOW);
    ret(kEperm);

    label(L_IOPRIO); /* ioprio_set(which, who): who 0 and IOPRIO_WHO_PROCESS (1) or IOPRIO_WHO_PGRP (2) */
    ld_arg(1);
    if_ne(0, L_EPERM);
    ld_arg(0);
    if_eq(1, L_ALLOW);
    if_eq(2, L_ALLOW);
    ret(kEperm);

    label(L_SETPGID); /* setpgid(pid, pgid): never into the reaper's group */
    ld_arg(1);
    if_eq(r, L_EPERM);
    ret(SECCOMP_RET_ALLOW);

    label(L_FCNTL); /* no signal owner, no signal choice, no O_ASYNC */
    ld_arg(1);
    if_eq(F_SETOWN, L_EPERM);
    if_eq(F_SETOWN_EX, L_EPERM);
    if_eq(F_SETSIG, L_EPERM);
    if_ne(F_SETFL, L_ALLOW);
    ld_arg(2);
    jmp(BPF_JMP | BPF_JSET | BPF_K, O_ASYNC, L_EPERM, L_ALLOW);

    label(L_IOCTL); /* the same through ioctl, and the terminal's foreground group and input queue */
    ld_arg(1);
    if_eq(FIOSETOWN, L_EPERM);
    if_eq(SIOCSPGRP, L_EPERM);
    if_eq(FIOASYNC, L_EPERM);
    if_eq(TIOCSPGRP, L_EPERM);
    if_eq(TIOCSTI, L_EPERM);
    ret(SECCOMP_RET_ALLOW);

    label(L_ALLOW);
    ret(SECCOMP_RET_ALLOW);
    label(L_EPERM);
    ret(kEperm);
    label(L_ENOSYS);
    ret(kEnosys);
    label(L_KILL);
    ret(SECCOMP_RET_KILL_PROCESS);

    struct sock_filter prog[sizeof g_prog / sizeof g_prog[0]];
    const int n = resolve(prog);
    if (n <= 0) return -1;
    struct sock_fprog fprog = {(unsigned short)n, prog};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return -1;
    return (int)syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &fprog);
#else
    (void)reaper;
    return -1; /* an architecture this filter does not know: refuse rather than run unguarded */
#endif
}

/* ---- finding and killing the tree ---- */

struct proc {
    pid_t pid, ppid;
    unsigned long long start;
    char state;
    char ours;
};

/* Reads /proc/<pid>/stat: state, ppid, start time. 0 on success. */
static int read_stat(pid_t pid, struct proc* p) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[1024];
    const ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    char* rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ') return -1;
    char state = 0;
    int ppid = 0;
    unsigned long long start = 0;
    /* after comm: state ppid pgrp session tty_nr tpgid flags minflt cminflt majflt cmajflt utime stime cutime cstime
     * priority nice num_threads itrealvalue starttime */
    if (sscanf(rp + 2, "%c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &state, &ppid,
               &start) != 3) {
        return -1;
    }
    p->pid = pid;
    p->ppid = ppid;
    p->state = state;
    p->start = start;
    p->ours = 0;
    return 0;
}

static struct proc* g_procs = NULL;
static size_t g_cap = 0;

/* One pass over the whole tree: every live descendant of this process, found by parent in one /proc snapshot, is
 * killed through a pidfd opened and then checked against the start time the snapshot saw, so a pid that changed hands
 * is never signalled. Returns how many it signalled; -1 when /proc could not be read (the caller tries again). */
static int sweep(pid_t self) {
    DIR* d = opendir("/proc");
    if (!d) return -1;
    size_t n = 0;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        char* end = NULL;
        const long pid = strtol(e->d_name, &end, 10);
        if (pid <= 1 || *end != '\0' || pid == self) continue;
        if (n == g_cap) {
            const size_t cap = g_cap ? g_cap * 2 : 1024;
            struct proc* grown = realloc(g_procs, cap * sizeof *grown);
            if (!grown) break; /* what was read so far still gets its pass */
            g_procs = grown;
            g_cap = cap;
        }
        if (read_stat((pid_t)pid, &g_procs[n]) == 0) ++n;
    }
    closedir(d);
    /* descendants: a process whose parent is this one or is already ours */
    for (int grew = 1; grew;) {
        grew = 0;
        for (size_t i = 0; i < n; ++i) {
            if (g_procs[i].ours) continue;
            if (g_procs[i].ppid == self) {
                g_procs[i].ours = 1;
                grew = 1;
                continue;
            }
            for (size_t j = 0; j < n; ++j) {
                if (g_procs[j].ours && g_procs[j].pid == g_procs[i].ppid) {
                    g_procs[i].ours = 1;
                    grew = 1;
                    break;
                }
            }
        }
    }
    int signalled = 0;
    for (size_t i = 0; i < n; ++i) {
        const struct proc* p = &g_procs[i];
        if (!p->ours || p->state == 'Z' || p->state == 'X') continue;
        const int pfd = (int)syscall(SYS_pidfd_open, p->pid, 0);
        struct proc now;
        if (pfd >= 0) {
            if (read_stat(p->pid, &now) == 0 && now.start == p->start) {
                (void)syscall(SYS_pidfd_send_signal, pfd, SIGKILL, NULL, 0);
                ++signalled;
            }
            close(pfd);
        } else if (errno == ENOSYS && p->ppid == self) {
            (void)kill(p->pid, SIGKILL); /* a kernel before pidfds: a direct child's pid is held until it is reaped */
            ++signalled;
        } else if (errno == ENOSYS && read_stat(p->pid, &now) == 0 && now.start == p->start) {
            (void)kill(p->pid, SIGKILL);
            ++signalled;
        }
    }
    return signalled;
}

/* Kills and reaps until this process has no child left. No bound on passes while anything is alive: the pause between
 * passes grows from 1 ms to 100 ms. */
static void end_tree(pid_t self) {
    long pause_ms = 1;
    for (;;) {
        const int n = sweep(self);
        int st = 0;
        pid_t r;
        while ((r = waitpid(-1, &st, WNOHANG)) > 0) {
        }
        if (r < 0 && errno == ECHILD && n <= 0) return;
        nap_ms(pause_ms);
        if (pause_ms < 100) pause_ms *= 2;
    }
}

static int is_kept(int fd, const int* keep, int nkeep) {
    for (int i = 0; i < nkeep; ++i) {
        if (keep[i] == fd) return 1;
    }
    return 0;
}

/* Closes every descriptor from 3 up except the kept ones. */
static void close_others(const int* keep, int nkeep) {
    int from = 3;
    for (;;) {
        int next = -1; /* the smallest kept fd at or above from */
        for (int i = 0; i < nkeep; ++i) {
            if (keep[i] >= from && (next < 0 || keep[i] < next)) next = keep[i];
        }
        const unsigned int hi = next < 0 ? ~0u : (unsigned int)next - 1;
        if (next < 0 || next > from) {
            if (syscall(SYS_close_range, (unsigned int)from, hi, 0) != 0) {
                const long max = sysconf(_SC_OPEN_MAX);
                for (long fd = from; fd <= (next < 0 ? (max > 0 ? max : 65536) : next - 1); ++fd) {
                    if (!is_kept((int)fd, keep, nkeep)) (void)close((int)fd);
                }
            }
        }
        if (next < 0) return;
        from = next + 1;
    }
}

static int write_file(const char* path, const char* text) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t want = (ssize_t)strlen(text);
    const ssize_t n = write(fd, text, (size_t)want);
    close(fd);
    return n == want ? 0 : -1;
}

int main(int argc, char** argv) {
    extern char** environ;
    if (argc < 5) return 124;
    const pid_t host = (pid_t)atoi(argv[1]);
    const char* cwd = argv[2];
    const int nkeep = atoi(argv[3]);
    if (nkeep < 0 || nkeep > 64 || 4 + nkeep >= argc) return 124;
    int keep[64];
    for (int i = 0; i < nkeep; ++i) keep[i] = atoi(argv[4 + i]);
    if (strcmp(argv[4 + nkeep], "--") != 0 || 5 + nkeep >= argc) return 124;
    char** cli_argv = argv + 5 + nkeep;

    (void)prctl(PR_SET_NAME, "nexus-reaper", 0, 0, 0);
    (void)setpgid(0, 0);
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) return 124;
    /* Not dumpable (the exec above made it dumpable again): its memory, /proc/<pid>/mem, oom_score_adj and the other
     * owner-writable /proc files are then refused to the tree. */
    if (prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) return 124;
    if (getppid() != host) return 125; /* the host died already */
    close_others(keep, nkeep);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGTERM, &sa, NULL);
    sigset_t none;
    sigemptyset(&none);
    (void)sigprocmask(SIG_SETMASK, &none, NULL);

    const pid_t self = getpid();
    const pid_t cli = fork();
    if (cli < 0) return 126;
    if (cli == 0) {
        signal(SIGTERM, SIG_DFL);
        (void)prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0); /* dies with the reaper */
        if (getppid() != self) _exit(124);
        /* A session of its own: no controlling terminal shared with the host, and a group no other session can join,
         * so kill(0, ...) and setpgid never reach the reaper's group. */
        if (setsid() < 0) _exit(124);
        /* Dumpable again (the exec would make it so anyway), so that its own /proc files are its own to write. */
        if (prctl(PR_SET_DUMPABLE, 1, 0, 0, 0) != 0) _exit(124);
        /* The tree is the OOM killer's first pick (raising one's own score needs no privilege; lowering it back
         * does), and cannot raise its own scheduling priority. */
        if (write_file("/proc/self/oom_score_adj", "1000") != 0) _exit(124);
        const struct rlimit zero = {0, 0};
        if (setrlimit(RLIMIT_RTPRIO, &zero) != 0 || setrlimit(RLIMIT_NICE, &zero) != 0) _exit(124);
        if (cwd[0] != '\0' && chdir(cwd) != 0) _exit(126);
        for (int i = 0; i < nkeep; ++i) {
            const int flags = fcntl(keep[i], F_GETFD);
            if (flags >= 0) (void)fcntl(keep[i], F_SETFD, flags & ~FD_CLOEXEC);
        }
        if (install_tree_guard(self) != 0) _exit(124);
        execve(cli_argv[0], cli_argv, environ);
        _exit(127);
    }
    /* The reaper holds no pipe end and no host descriptor: the CLI's stdout reaches EOF when the tree is gone. */
    const int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull >= 0) {
        (void)dup2(devnull, STDIN_FILENO);
        (void)dup2(devnull, STDOUT_FILENO);
        (void)dup2(devnull, STDERR_FILENO);
        close(devnull);
    }
    for (int i = 0; i < nkeep; ++i) (void)close(keep[i]);

    int code = 0;
    for (;;) {
        if (g_term || getppid() != host) { /* stopped, or the host is gone */
            end_tree(self);
            _exit(128 + SIGTERM);
        }
        int st = 0;
        const pid_t r = waitpid(-1, &st, WNOHANG);
        if (r == 0) {
            nap_ms(20);
            continue;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            break; /* ECHILD: nothing left */
        }
        if (r == cli) {
            code = WIFEXITED(st) ? WEXITSTATUS(st) : (WIFSIGNALED(st) ? 128 + WTERMSIG(st) : 1);
            end_tree(self); /* the session is over: whatever the CLI left behind goes with it */
            break;
        }
    }
    return code;
}
