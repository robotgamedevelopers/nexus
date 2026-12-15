# The Android build's own tests, included by cmake/android.cmake once its targets are made (a deferred call, which may
# not add a directory). Every test of an Android build runs on the build machine through qemu's user mode, ctest's
# emulator (cmake/android.cmake): the shared libraries' unit tests (tests/sync, tests/accounts, tests/wire, ...) as
# the desktop runs them, and these.
#
# android_unit_build_parts: the build holds no processes and no macOS (src/build_parts.h), and the program is Android
# arm64's. Its reversed witness, android_unit_build_parts_planted, expects processes and must fail.
#
# The app itself (libnexus.so, NEXUS_ANDROID_WINDOW) is a shared library over Android's own loader, which qemu's user
# mode has not: it is built here, and run on a device (docs/android.md, "The app").

add_executable(android_unit_build_parts ${PROJECT_SOURCE_DIR}/tests/android/build_parts_unit.cpp)
target_compile_options(android_unit_build_parts PRIVATE ${NEXUS_WARNINGS})
target_include_directories(android_unit_build_parts PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME android_unit_build_parts COMMAND android_unit_build_parts)
set_tests_properties(android_unit_build_parts PROPERTIES LABELS "unit;android" TIMEOUT 30)

add_executable(android_unit_build_parts_planted ${PROJECT_SOURCE_DIR}/tests/android/build_parts_unit.cpp)
target_compile_options(android_unit_build_parts_planted PRIVATE ${NEXUS_WARNINGS})
target_compile_definitions(android_unit_build_parts_planted PRIVATE NEXUS_TEST_EXPECT_PROCESSES=1)
target_include_directories(android_unit_build_parts_planted PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME android_unit_build_parts_planted COMMAND android_unit_build_parts_planted)
set_tests_properties(android_unit_build_parts_planted PROPERTIES LABELS "unit;android" TIMEOUT 30 WILL_FAIL TRUE)

# android_launch_unit: what the app reads at launch (src/android_launch.h): the launch intent's extras as the iOS app's
# arguments, the arguments with every refusal, and the app's directories (HOME, no_backup, the public line's copy).
add_executable(android_launch_unit ${PROJECT_SOURCE_DIR}/tests/android/launch_unit.cpp)
target_compile_options(android_launch_unit PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(android_launch_unit PRIVATE nexus_android_launch)
add_test(NAME android_launch_unit COMMAND android_launch_unit)
set_tests_properties(android_launch_unit PROPERTIES LABELS "unit;android" TIMEOUT 30)

# Where the tests below keep their directories (each makes only its own last level, as on iOS).
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/tests/android)

# android_ssh_unit: the in-app ssh's parts that need no connection (tests/ios/ssh_unit.cpp, iOS's own cases), in a
# directory of its own: the commands read, the device key's public line, known hosts, the key kept and refused, and the
# key exchange offered (post-quantum alone, in this build's libssh2).
add_executable(android_ssh_unit ${PROJECT_SOURCE_DIR}/tests/ios/ssh_unit.cpp)
target_compile_options(android_ssh_unit PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(android_ssh_unit PRIVATE nexus_android_link nexus_libssh2)
add_test(NAME android_ssh_unit COMMAND android_ssh_unit ${CMAKE_BINARY_DIR}/tests/android/ssh)
set_tests_properties(android_ssh_unit PROPERTIES LABELS "unit;android" TIMEOUT 30)

# android_ssh_functional: the in-app ssh end to end (tests/ios/ssh_functional.cpp), through qemu, against iOS's fixture
# (tests/ios/sshd_fixture.sh) on the build machine: an sshd of the test's own on 127.0.0.1 allowing only the
# post-quantum hybrids, behind the real tools/nexus-ios-gate, and a second allowing only classical exchanges, which the
# link must refuse, as it must a changed host key.
set(android_sshd_dir ${CMAKE_BINARY_DIR}/tests/android/sshd)
add_executable(android_ssh_functional ${PROJECT_SOURCE_DIR}/tests/ios/ssh_functional.cpp)
target_compile_options(android_ssh_functional PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(android_ssh_functional PRIVATE nexus_android_link)
add_test(NAME android_sshd_start COMMAND sh ${PROJECT_SOURCE_DIR}/tests/ios/sshd_fixture.sh start ${android_sshd_dir}
    ${PROJECT_SOURCE_DIR}/tools/nexus-ios-gate)
add_test(NAME android_sshd_stop COMMAND sh ${PROJECT_SOURCE_DIR}/tests/ios/sshd_fixture.sh stop ${android_sshd_dir})
add_test(NAME android_ssh_functional COMMAND android_ssh_functional ${android_sshd_dir})
set_tests_properties(android_sshd_start PROPERTIES LABELS "functional;android" TIMEOUT 30
    FIXTURES_SETUP android_sshd)
set_tests_properties(android_sshd_stop PROPERTIES LABELS "functional;android" TIMEOUT 30
    FIXTURES_CLEANUP android_sshd)
set_tests_properties(android_ssh_functional PROPERTIES LABELS "functional;android" TIMEOUT 60
    FIXTURES_REQUIRED android_sshd)

# android_form_unit: the tablet's form and its insets, with no device (tests/android/form_unit.cpp): the form factor from
# the window's smaller side (idiom.h), and the window's insets from the activity's pixels (NexusActivity.java) through
# Prax's own arithmetic (its Android backend's androidFrameInsets, compiled here from the pinned source, as Prax's test
# compiles it) to the box nexus lays out in (keyboard_room.h). Prax's file is built apart, without nexus's warnings.
set(nexus_android_prax_input_source ${prax_SOURCE_DIR}/lib/app/backends/android/src/android_input.cpp)
if(NEXUS_PRAX_PIN STREQUAL "main" AND NOT EXISTS ${nexus_android_prax_input_source})
    # The fork's main has the Android backend (from nexus-v2-upstream, the plan's F2), so this is only a guard: should a
    # newer main move the file, a stand-in that fails to compile, so this target and the test over it show as not built
    # in the prax-upstream job's table, and the rest of the configure goes on (cmake/prax.cmake).
    set(nexus_android_prax_input_source ${CMAKE_BINARY_DIR}/generated/prax_android_input_missing.cpp)
    file(WRITE ${nexus_android_prax_input_source}
        "#error \"Prax at the main pin has no lib/app/backends/android/src/android_input.cpp (cmake/prax.cmake)\"\n")
endif()
add_library(nexus_android_prax_input OBJECT ${nexus_android_prax_input_source})
target_include_directories(nexus_android_prax_input PUBLIC ${prax_SOURCE_DIR}
    $<TARGET_PROPERTY:pr_app,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(nexus_android_prax_input PUBLIC prax::core prax::core_cpp prax::color prax::geom prax::surface)
add_executable(android_form_unit ${PROJECT_SOURCE_DIR}/tests/android/form_unit.cpp)
target_compile_options(android_form_unit PRIVATE ${NEXUS_WARNINGS})
target_include_directories(android_form_unit PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(android_form_unit PRIVATE nexus_android_prax_input)
add_test(NAME android_form_unit COMMAND android_form_unit)
set_tests_properties(android_form_unit PROPERTIES LABELS "unit;android" TIMEOUT 30)

# android_keys_unit: the tablet's keys and soft keyboard (tests/android/keys_unit.cpp): a hardware key's code and meta
# through Prax's own key table (androidKeyOf, androidModifiersOf, compiled from the pinned source) to the key and
# modifiers nexus's shared rules read (the queue keys, Alt as Command, edit_keys.h); the input connection's edits as the
# window's events (src/android_ime.h); a key's character as text.
add_executable(android_keys_unit ${PROJECT_SOURCE_DIR}/tests/android/keys_unit.cpp)
target_compile_options(android_keys_unit PRIVATE ${NEXUS_WARNINGS})
target_include_directories(android_keys_unit PRIVATE ${PROJECT_SOURCE_DIR}/src "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(android_keys_unit PRIVATE nexus_android_prax_input nexus_android_ime)
add_test(NAME android_keys_unit COMMAND android_keys_unit)
set_tests_properties(android_keys_unit PROPERTIES LABELS "unit;android" TIMEOUT 30)

# android_touch_pan_unit: a finger's drag as the pan iOS makes of it (src/touch_pan.h): a tap passes, a drag past the
# slop cancels its pointer and scrolls 1:1, a flick coasts with UIScrollView's decay, a press stops a coast and is no
# press, and what must not pan does not.
add_executable(android_touch_pan_unit ${PROJECT_SOURCE_DIR}/tests/android/touch_pan_unit.cpp)
target_compile_options(android_touch_pan_unit PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(android_touch_pan_unit PRIVATE nexus_touch_pan)
add_test(NAME android_touch_pan_unit COMMAND android_touch_pan_unit)
set_tests_properties(android_touch_pan_unit PROPERTIES LABELS "unit;android" TIMEOUT 30)

# android_soft_keyboard_unit: when the soft keyboard comes up (src/soft_keyboard.h): only a tap on the prompt brings
# it, with no hardware keyboard; never the app starting or coming back, nor a tab switch focusing the prompt.
add_executable(android_soft_keyboard_unit ${PROJECT_SOURCE_DIR}/tests/android/soft_keyboard_unit.cpp)
target_compile_options(android_soft_keyboard_unit PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(android_soft_keyboard_unit PRIVATE nexus_touch_pan)
add_test(NAME android_soft_keyboard_unit COMMAND android_soft_keyboard_unit)
set_tests_properties(android_soft_keyboard_unit PROPERTIES LABELS "unit;android" TIMEOUT 30)
