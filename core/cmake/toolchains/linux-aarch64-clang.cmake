# Linux on arm64 with the host's clang and lld, over the C and C++ libraries of Arm's GNU toolchain for
# aarch64-none-linux-gnu (.github/core-toolchains.sh fetches it; pass -DCORE_ARM_TOOLCHAIN=<its directory>).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_CXX_COMPILER_TARGET aarch64-none-linux-gnu)
set(CMAKE_CXX_COMPILER_EXTERNAL_TOOLCHAIN ${CORE_ARM_TOOLCHAIN})
set(CMAKE_SYSROOT ${CORE_ARM_TOOLCHAIN}/aarch64-none-linux-gnu/libc)
set(CMAKE_EXE_LINKER_FLAGS_INIT -fuse-ld=lld)
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES CORE_ARM_TOOLCHAIN)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
