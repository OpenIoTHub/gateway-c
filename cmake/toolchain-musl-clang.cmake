# 用 clang + lld 配合 musl 交叉工具链的 sysroot / libgcc 做静态链接的 Linux 构建。
# 适用于"musl-gcc 本身无法在构建机上运行"的情况（例如 musl.cc 的 Linux 宿主工具链装在 macOS 上）。
#
#   cmake -S gateway/gateway-c -B build/gateway-c-musl \
#         -DCMAKE_TOOLCHAIN_FILE=gateway/gateway-c/cmake/toolchain-musl-clang.cmake \
#         -DOIH_MUSL_TRIPLE=x86_64-linux-musl -DOIH_MUSL_PREFIX=/usr/local \
#         -DOIH_CLANG=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/darwin-x86_64/bin/clang \
#         -DOIH_STATIC=ON
#
# OIH_MUSL_PREFIX 下应有 <triple>/include、<triple>/lib（musl 的 crt1.o / libc.a）与
# lib/gcc/<triple>/<版本>（crtbeginT.o / libgcc.a）。
set(OIH_MUSL_TRIPLE "x86_64-linux-musl" CACHE STRING "musl 目标三元组")
set(OIH_MUSL_PREFIX "/usr/local" CACHE PATH "musl 交叉工具链的安装前缀")
set(OIH_CLANG "clang" CACHE FILEPATH "带 lld 的 clang（例如 Android NDK 自带的）")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES OIH_MUSL_TRIPLE OIH_MUSL_PREFIX OIH_CLANG)

set(CMAKE_SYSTEM_NAME Linux)
string(REGEX REPLACE "-.*$" "" CMAKE_SYSTEM_PROCESSOR "${OIH_MUSL_TRIPLE}")

set(CMAKE_C_COMPILER "${OIH_CLANG}")
set(CMAKE_C_COMPILER_TARGET "${OIH_MUSL_TRIPLE}")
set(CMAKE_SYSROOT "${OIH_MUSL_PREFIX}/${OIH_MUSL_TRIPLE}")
set(CMAKE_C_FLAGS_INIT "--gcc-toolchain=${OIH_MUSL_PREFIX}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "--gcc-toolchain=${OIH_MUSL_PREFIX} -fuse-ld=lld")

set(CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
