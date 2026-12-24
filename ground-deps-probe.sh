set -eu
ccache --version | head -1; ninja --version; cmake --version | head -1; g++ --version | head -1
export CCACHE_DIR=/tmp/cc CMAKE_C_COMPILER_LAUNCHER=ccache CMAKE_CXX_COMPILER_LAUNCHER=ccache
src() { mkdir -p "$1/nexus/nexus/app"; cp -r /srv/v2p/w/nexus/core "$1/nexus/nexus/"; cp -r /srv/v2p/w/nexus/app/jobs /srv/v2p/w/nexus/app/vault /srv/v2p/w/nexus/app/common "$1/nexus/nexus/app/"; }
build() { export CCACHE_BASEDIR="$1/nexus"; cmake -S "$1/nexus/nexus/app/jobs" -B "$1/nexus/v2-build/e/jobs" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNEXUS_APP_JOBS_TESTS=ON -DNEXUS_APP_JOBS_MODELS=OFF >/dev/null; ninja -C "$1/nexus/v2-build/e/jobs" -j8 | tail -1; }
show() { echo "-- $2"; ninja -C "$1/nexus/v2-build/e/jobs" -t deps CMakeFiles/app_jobs_dst.dir/tests/jobs_dst_test.cpp.o | grep -E 'deps|jobs.h|No such' ; }
A=/tmp/r1/_work; B=/tmp/r2/_work
src $A; build $A; show $A "runner 1, cold cache"
src $B; build $B; show $B "runner 2, hits from runner 1"
ccache -s | head -8
sleep 1; touch $B/nexus/nexus/app/jobs/jobs.h; echo "-- runner 2 after touching jobs.h"; ninja -C $B/nexus/v2-build/e/jobs -n | grep -c Building
