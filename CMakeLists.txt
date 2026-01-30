cmake_minimum_required(VERSION 3.20)
project(htn
    VERSION 1.1.0
    DESCRIPTION "HTN: multithreaded epoll TCP server"
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()
set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
             Debug Release RelWithDebInfo Asan Tsan)

# -march=native is a big win for the hot loops but bakes in the build host's
# ISA. Off for container images, which must run on whatever the host is.
option(HTN_NATIVE   "Build with -march=native in Release" ON)
option(HTN_BUILD_BENCH "Build the benchmark binaries"     ON)
option(HTN_BUILD_TESTS "Build the unit test suites"       ON)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR
        "htn targets Linux: it needs epoll, eventfd, signalfd, timerfd and "
        "SO_REUSEPORT. Build inside WSL, a container, or a Linux host.")
endif()

add_compile_options(
    -Wall -Wextra -Wpedantic
    -Wshadow -Wconversion -Wstrict-prototypes
    -Wmissing-prototypes
    -Werror=implicit-function-declaration
    -D_GNU_SOURCE
)

# ---------- extra build types ------------------------------------------------
# Asan = AddressSanitizer + UBSan: use-after-free, leaks, overflow, UB.
set(CMAKE_C_FLAGS_ASAN
    "-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"
    CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_ASAN
    "-fsanitize=address,undefined" CACHE STRING "" FORCE)

# Tsan = ThreadSanitizer: the check that the share-nothing claim is real.
set(CMAKE_C_FLAGS_TSAN
    "-O1 -g -fno-omit-frame-pointer -fsanitize=thread"
    CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_TSAN
    "-fsanitize=thread" CACHE STRING "" FORCE)

if(CMAKE_BUILD_TYPE STREQUAL "Release" AND HTN_NATIVE)
    add_compile_options(-march=native)
endif()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# ---------- static library (reused by exe, tests and benches) ----------------
add_library(htn_lib STATIC
    src/admin.c
    src/conn.c
    src/events.c
    src/framer.c
    src/hdr.c
    src/log.c
    src/logring.c
    src/net.c
    src/pool.c
    src/proto.c
    src/server.c
    src/spsc.c
    src/worker.c
)
target_include_directories(htn_lib PUBLIC include)
target_link_libraries(htn_lib PUBLIC Threads::Threads)

# ---------- server executable ------------------------------------------------
add_executable(htn src/main.c)
target_link_libraries(htn PRIVATE htn_lib)

# ---------- benchmarks -------------------------------------------------------
if(HTN_BUILD_BENCH)
    add_executable(bench_spsc bench/bench_spsc.c)
    target_link_libraries(bench_spsc PRIVATE htn_lib)

    add_executable(htn_load bench/htn_load.c)
    target_link_libraries(htn_load PRIVATE htn_lib)
endif()

# ---------- tests ------------------------------------------------------------
if(HTN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

message(STATUS "htn ${PROJECT_VERSION} | build=${CMAKE_BUILD_TYPE} "
               "native=${HTN_NATIVE} tests=${HTN_BUILD_TESTS} bench=${HTN_BUILD_BENCH}")
