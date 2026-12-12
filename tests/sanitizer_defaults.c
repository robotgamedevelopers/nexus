/* The sanitizers' own defaults, built into every program of a build configured with NEXUS_SANITIZER_REPORTS
 * (cmake/sanitizer_reports.cmake): each report goes to a file of its own under NEXUS_SANITIZER_REPORT_DIR, which
 * .github/sanitizers.sh reads after its run and fails on. Baked in, not only given in ASAN_OPTIONS, so that a program
 * started with a cleaned environment (the server's drivers, a Python test's env=) still reports there; options in the
 * environment are read after these and win. */

#ifndef NEXUS_SANITIZER_REPORT_DIR
#error "NEXUS_SANITIZER_REPORT_DIR is the directory the sanitizers' reports go to"
#endif

const char* __asan_default_options(void);
const char* __ubsan_default_options(void);
const char* __lsan_default_options(void);

const char* __asan_default_options(void) {
    return "halt_on_error=1:detect_leaks=1:log_path=" NEXUS_SANITIZER_REPORT_DIR "/asan";
}

const char* __ubsan_default_options(void) {
    return "halt_on_error=1:print_stacktrace=1:log_path=" NEXUS_SANITIZER_REPORT_DIR "/ubsan";
}

const char* __lsan_default_options(void) {
    return "log_path=" NEXUS_SANITIZER_REPORT_DIR "/lsan";
}
