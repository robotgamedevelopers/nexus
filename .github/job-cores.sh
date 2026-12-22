# The parallelism for a CI job's compiles, in two modes.
#
# job-cores.sh (no argument): the runner's share of its host's cores, NOVA_JOB_CORES, which each fleet runner exports
# for every repository's jobs on that machine (2 on amd, hetzner, hulk and intel; 4 on vision and captain), so that
# compiles sharing a host do not each ask for the whole machine; the machine's core count where it is unset or not a
# positive integer. ci.yml (its claude-driver job's JOBS), tailscale.yml, models.yml and nightly.yml read it this way, as
# `JOBS=$(sh .github/job-cores.sh)`; tests keep the machine's core count, TEST_JOBS, and ci.yml's opening comment says
# why. Windows does the same in pwsh (windows.yml).
#
# job-cores.sh nexus: nexus's own share, NEXUS_JOB_CORES, for the v2 jobs' build environment (.github/v2-build-env.sh,
# the fleet-build and hosted-caches actions: JOBS, CARGO_BUILD_JOBS). NOVA_JOB_CORES is every repository's share and too
# small for a v2 leg's 2 minutes on amd and hetzner (2), so nexus does not read it there; a machine whose registry record
# sets NEXUS_JOB_CORES in its runner_env (vision: 8 of 64 threads, eight runners) gets that many compile jobs, capped at
# the core count. Unset, empty or not a positive integer: the core count, as before (amd, hetzner).
#
# job-cores.sh nexus-tests: the test parallelism to go with it (TEST_JOBS). ctest's tests are light and many wait on I/O
# and timers, so a compile share is too small for them: with NEXUS_JOB_CORES set, TEST_JOBS is four times it, capped at
# the core count; unset, the core count. Measured on vision (64 threads) on 2026-12-22, v2-unified's 345 tests, warm,
# with ctest's cost data: -j8 116 s, -j16 65-67 s, -j32 39 s, -j64 32 s (the longest test, app_wall_dst, takes about
# 30 s alone); at -j32 the machine's load rose by about 6 (docs/ci-tiers.md, "Each job's share of a machine").
#
# A value of more than six digits is not a share (no machine has a million cores) and reads as not a positive integer:
# the shell's arithmetic is 64-bit, so 2^62 times four is 0 (and `ctest -j 0` is unbounded) and 2^63-1 times four is -4,
# and a 20-digit value would print itself.
#
# Prints the number, and says on stderr (the step's log) which it used. JOB_CORES_NPROC stands in for the machine's
# core count in the self-test alone (.github/job-cores-selftest.sh, tests/ci/job-cores/cases.txt).
mode=${1:-}
if [ -n "${JOB_CORES_NPROC:-}" ]; then
  ncpu=$JOB_CORES_NPROC
elif command -v nproc >/dev/null 2>&1; then
  ncpu=$(nproc)
else
  ncpu=$(sysctl -n hw.ncpu)
fi
host=$(hostname -s 2>/dev/null || echo host)
case "$mode" in
  '')
    cores=${NOVA_JOB_CORES:-}
    case "$cores" in
      '' | *[!0-9]* | 0* | ???????*)
        cores=$ncpu
        echo "NOVA_JOB_CORES on $host is '${NOVA_JOB_CORES-unset}', not a positive integer of at most six digits: jobs use the core count, $cores" >&2
        ;;
      *)
        echo "NOVA_JOB_CORES on $host is $cores: jobs use it" >&2
        ;;
    esac
    ;;
  nexus | nexus-tests)
    share=${NEXUS_JOB_CORES:-}
    case "$share" in
      '' | *[!0-9]* | 0* | ???????*)
        cores=$ncpu
        echo "NEXUS_JOB_CORES on $host is '${NEXUS_JOB_CORES-unset}', not a positive integer of at most six digits: nexus's $mode uses the core count, $cores" >&2
        ;;
      *)
        if [ "$mode" = nexus-tests ]; then cores=$((share * 4)); else cores=$share; fi
        if [ "$cores" -gt "$ncpu" ]; then cores=$ncpu; fi
        echo "NEXUS_JOB_CORES on $host is $share: nexus's $mode uses $cores (of $ncpu cores)" >&2
        ;;
    esac
    ;;
  *)
    echo "job-cores.sh: unknown mode '$mode' (none, nexus or nexus-tests)" >&2
    exit 2
    ;;
esac
echo "$cores"
