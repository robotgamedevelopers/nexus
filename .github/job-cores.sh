# The parallelism for a CI job's compiles (ci.yml and nightly.yml, as `JOBS=$(sh .github/job-cores.sh)`; tests keep
# the machine's core count, TEST_JOBS, and ci.yml's opening comment says why): the runner's share of its host's cores,
# NOVA_JOB_CORES, which each fleet runner exports, so that compiles sharing a host do not each ask for the whole
# machine; the machine's core count where it is unset or not a positive integer. Prints the
# number, and says on stderr (the step's log) which it used. Windows does the same in pwsh (windows.yml).
#
# Where the fleet does not set NOVA_JOB_CORES, a host whose cores several nexus-pr runners share gets its share here, by
# the runner's name, so that jobs running side by side do not each ask for the whole machine (2026-12-11: three v2 jobs
# at once on mini-m5 each compiled with -j 18):
#   mini-m5-1, -2, -3   18 cores, 3 nexus-pr runners: 6 each
# The fleet's runner_env NOVA_JOB_CORES, when set, is the share instead.
cores=${NOVA_JOB_CORES:-}
if [ -z "$cores" ]; then
  case "${RUNNER_NAME:-}" in
    mini-m5-[0-9]*)
      echo "NOVA_JOB_CORES is unset on runner $RUNNER_NAME: its share of mini-m5's 18 cores, 6" >&2
      echo 6
      exit 0
      ;;
  esac
fi
case "$cores" in
  '' | *[!0-9]* | 0*)
    if command -v nproc >/dev/null 2>&1; then
      cores=$(nproc)
    else
      cores=$(sysctl -n hw.ncpu)
    fi
    echo "NOVA_JOB_CORES on $(hostname -s) is '${NOVA_JOB_CORES-unset}', not a positive integer: jobs use the core count, $cores" >&2
    ;;
  *)
    echo "NOVA_JOB_CORES on $(hostname -s) is $cores: jobs use it" >&2
    ;;
esac
echo "$cores"
