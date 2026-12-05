# TLC's worker count and the JVM's flags for one run, shared by tests/model/tlc.cmake and tests/store/tlc.cmake.
# In: WORKERS, the instance's worker count (its tlc_test or store_tlc_test call; 2 unless given), and the environment
# variable NEXUS_TLC_CORES, the cores this CI job may use (ci.yml's model job sets it from the runner's share at run
# time; unset in a login session), and NEXUS_TLC_CDS or NEXUS_TLC_CDS_DUMP (below). Out: tlc_workers, the count TLC
# runs with, and tlc_jvm, the JVM's flags.
#
# The run takes at most NEXUS_TLC_CORES workers: more workers than the job's cores do not finish sooner on a shared
# host, they spend the job's share on contention (MCSupervisorSwitch.cfg: 162 CPU s on four workers, 288 on eight, the
# same 45-49 s). The JIT and collector follow the instance's own size, WORKERS, not the cut count: a large instance cut
# to two workers keeps the optimising compiler, which it needs (MCSupervisorSwitch.cfg on two workers under the client
# compiler alone ran past 300 s; see the CMakeLists beside each instance for its times).

if(NOT DEFINED WORKERS OR "${WORKERS}" STREQUAL "")
    set(WORKERS 2)
endif()
set(tlc_workers ${WORKERS})
set(job_cores "$ENV{NEXUS_TLC_CORES}")
if(job_cores MATCHES "^[1-9][0-9]*$" AND tlc_workers GREATER job_cores)
    message("TLC: ${WORKERS} workers cut to ${job_cores}, this job's cores (NEXUS_TLC_CORES)")
    set(tlc_workers ${job_cores})
endif()
# Every check gets a 16 MB thread stack: TLC evaluates a RECURSIVE operator one Java frame group per level, and a
# trace check's long walk (PromptAttachments.tla's Merge and SumOf over a 1000-step trace) passes the default 1 MB
# under the client compiler with java.lang.StackOverflowError. The stack is reserved, not committed, until used.
# The JVM's own threads, sized to the run. Left alone, each JVM starts a garbage collector thread for most cores and
# several compiler threads, and ctest runs one JVM per core: on a busy machine those threads, not TLC, use the cores.
if(WORKERS GREATER 2)
    set(tlc_jvm -Xss16m -XX:+UseParallelGC -XX:ParallelGCThreads=${tlc_workers})
else()
    # A witness or a trace check runs for a second or two: the client compiler alone and the serial collector.
    # A heap of 2 GB, not the JVM's default quarter of the machine's memory (26 GB on hetzner2, more on vision): the
    # default heap cost each check about 0.06 s of its 0.69 (hetzner2, 2026-12-04), and a check's speed no longer
    # depends on its machine's memory.
    set(tlc_jvm -Xss16m -XX:+UseSerialGC -XX:TieredStopAtLevel=1 -Xmx2g)
endif()
# NEXUS_TLC_CDS, when set, is a class-data archive of TLC's classes (a JVM's dynamic archive, made by one check run with
# NEXUS_TLC_CDS_DUMP set to its path; a job of many checks makes one, by hand or in a workflow): each JVM maps TLC's classes from it rather
# than loading them from the jar, about 0.08 s of a check's 0.69 (hetzner2, 2026-12-04). A JVM that cannot map it says
# so and loads from the jar; a path that names no file is refused.
if(NOT "$ENV{NEXUS_TLC_CDS_DUMP}" STREQUAL "")
    list(APPEND tlc_jvm "-XX:ArchiveClassesAtExit=$ENV{NEXUS_TLC_CDS_DUMP}")
elseif(NOT "$ENV{NEXUS_TLC_CDS}" STREQUAL "")
    if(NOT EXISTS "$ENV{NEXUS_TLC_CDS}")
        message(FATAL_ERROR "NEXUS_TLC_CDS is $ENV{NEXUS_TLC_CDS}, which does not exist: make it with one check run "
            "with NEXUS_TLC_CDS_DUMP set to that path, or unset NEXUS_TLC_CDS")
    endif()
    list(APPEND tlc_jvm "-XX:SharedArchiveFile=$ENV{NEXUS_TLC_CDS}")
endif()
