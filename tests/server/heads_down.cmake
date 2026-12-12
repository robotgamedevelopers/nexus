add_executable(heads_down_walk heads_down_walk.cpp)
target_link_libraries(heads_down_walk PRIVATE nexus_supervisor)
target_compile_options(heads_down_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk heads_down_walk)

tlc_test(tlc_heads_down HeadsDown HeadsDown.cfg pass)
tlc_test(tlc_heads_down_keep_rejected HeadsDown witnesses/WHeadsDownKeep.cfg invariant PROPERTY StopClears)
tlc_test(tlc_heads_down_repeat_rejected HeadsDown witnesses/WHeadsDownRepeat.cfg invariant PROPERTY OneReport)
tlc_test(tlc_heads_down_trace HeadsDownTrace HeadsDownTrace.cfg pass
         SIMPLEWALK heads_down_walk DATA HeadsDownTraceData SEED 1 STEPS 18)
tlc_test(tlc_heads_down_trace_skip_stop_rejected HeadsDownTrace HeadsDownTrace.cfg invariant PROPERTY Matches
         SIMPLEWALK heads_down_walk DATA HeadsDownTraceData SEED 1 STEPS 18 FAULTY skip-stop)
