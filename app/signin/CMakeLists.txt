# Secrets and sign-ins over sync (swap row 4.13, piece D5 of the window port): v1.0.80's secret desk, sign-in desk and
# window side (src/sync/secrets.*, src/sync/signin.*, src/signin_gate.*, src/sync/sign_in_notices.*), the server's rules
# around them (signin_hub.*), and the sealed channel a window and the server speak over (private_link.*).
cmake_minimum_required(VERSION 3.20)
project(nexus_app_signin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(APP_SIGNIN_TESTS "Build and register app/signin's tests" ON)
option(APP_SIGNIN_MODELS "Register app/signin's TLA+ model and trace checks (requires java and TLA2TOOLS_JAR)" OFF)

if(MSVC)
    set(app_signin_warnings /W4 /w44061 /w44062 /WX /permissive- /utf-8)
else()
    set(app_signin_warnings -Wall -Wextra -Wpedantic -Wconversion -Wno-sign-conversion -Wswitch-enum -Werror)
endif()

add_library(nexus_app_signin STATIC
    secrets.h
    secrets.cpp
    signin.h
    signin.cpp
    sign_in_notices.h
    sign_in_notices.cpp
    private_state.h
    private_state.cpp
    private_link.h
    private_link.cpp
    signin_hub.h
    signin_hub.cpp
    signin_gate.h
    signin_gate.cpp
    json_peek.h
    json_peek.cpp
    vendor_login.h
    vendor_login.cpp
    login_page.h
    login_page.cpp
    login_run.h)
if(WIN32)
    # The server runs on macOS and Linux (Windows: inside WSL): here a run only says that it cannot.
    target_sources(nexus_app_signin PRIVATE login_run_win32.cpp)
else()
    target_sources(nexus_app_signin PRIVATE login_home.h login_home.cpp login_run.cpp)
endif()
target_include_directories(nexus_app_signin PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../core)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(nexus_app_signin PUBLIC nexus_app_sync nexus_app_vault Threads::Threads)
if(WIN32)
    target_link_libraries(nexus_app_signin PRIVATE ws2_32)
endif()
target_compile_options(nexus_app_signin PRIVATE ${app_signin_warnings})

if(APP_SIGNIN_TESTS OR APP_SIGNIN_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(APP_SIGNIN_MODELS)
    add_subdirectory(models)
endif()
