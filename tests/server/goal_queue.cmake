# The goal queues' layout is carried by the actual supervisor and swap record.
add_executable(goal_queue_walk goal_queue_walk.cpp)
target_link_libraries(goal_queue_walk PRIVATE nexus_supervisor nexus_durable)
target_include_directories(goal_queue_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(goal_queue_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk goal_queue_walk)

tlc_test(tlc_goal_queue GoalQueue GoalQueue.cfg pass)
tlc_test(tlc_goal_queue_flatten_rejected GoalQueue witnesses/WGoalQueueFlatten.cfg invariant PROPERTY AtomicGoal)
tlc_test(tlc_goal_queue_giveback_rejected GoalQueue witnesses/WGoalQueueGiveBack.cfg invariant PROPERTY GoalsAccounted)
foreach(seed 1 7 17)
    tlc_test(tlc_goal_queue_trace_seed_${seed} GoalQueueTrace GoalQueueTrace.cfg pass SIMPLEWALK goal_queue_walk
             DATA GoalQueueTraceData SEED ${seed} STEPS 80)
endforeach()
tlc_test(tlc_goal_queue_trace_unmark_rejected GoalQueueTrace GoalQueueTrace.cfg invariant PROPERTY Matches
         SIMPLEWALK goal_queue_walk DATA GoalQueueTraceData SEED 1 STEPS 80 FAULTY unmark)
tlc_test(tlc_goal_queue_trace_explicit_only_rejected GoalQueueTrace witnesses/WGoalQueueExplicitOnly.cfg
         invariant PROPERTY MissedAutoJoin SIMPLEWALK goal_queue_walk DATA GoalQueueTraceData SEED 1 STEPS 80)
