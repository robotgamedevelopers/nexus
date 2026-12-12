/* Query the running process's Seatbelt policy without opening a directory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* libSystem's Seatbelt SPI. The public sandbox.h only declares sandbox_init. */
extern int sandbox_check(pid_t, const char *, int, ...);
enum { SANDBOX_FILTER_PATH = 1 };

static int check_directory(const char *label, const char *path, int expected)
{
    if (path == NULL || path[0] != '/') {
        fprintf(stderr, "%s: missing absolute test path\n", label);
        return 1;
    }

    int result = sandbox_check(getpid(), "file-read-data", SANDBOX_FILTER_PATH, path);
    if (result != expected) {
        fprintf(stderr, "%s: unexpected policy result (%d)\n", label, result);
        return 1;
    }
    printf("%s: %s\n", label, expected ? "denied" : "allowed");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("grok 1.0.88 (2fe3608f7398)");
        return 0;
    }

    int failed = check_directory("room", getenv("NEXUS_TEST_ROOM"), 0);
    /* macOS needs literal / at launch. Check the boundaries below it. */
    failed |= check_directory("users", "/Users", 1);
    failed |= check_directory("volumes", "/Volumes", 1);
    failed |= check_directory("library", "/Library", 1);
    failed |= check_directory("data-users", "/System/Volumes/Data/Users", 1);
    if (argc == 2 && strcmp(argv[1], "--project") == 0)
        failed |= check_directory("system", "/System", 1);
    failed |= check_directory("home", getenv("NEXUS_TEST_OPERATOR_HOME"), 1);
    failed |= check_directory("peer", getenv("NEXUS_TEST_PEER_HOME"), 1);
    return failed;
}
