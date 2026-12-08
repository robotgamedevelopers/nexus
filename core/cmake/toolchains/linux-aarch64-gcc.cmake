# Linux on arm64 with gcc: Arm's GNU toolchain for aarch64-none-linux-gnu (.github/core-toolchains.sh fetches it;
# pass -DCORE_ARM_TOOLCHAIN=<its directory>). Its glibc is the sysroot.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER ${CORE_ARM_TOOLCHAIN}/bin/aarch64-none-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER ${CORE_ARM_TOOLCHAIN}/bin/aarch64-none-linux-gnu-g++)
set(CMAKE_SYSROOT ${CORE_ARM_TOOLCHAIN}/aarch64-none-linux-gnu/libc)
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES CORE_ARM_TOOLCHAIN)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
