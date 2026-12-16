cmake_minimum_required(VERSION 3.23)
project(agora VERSION 0.1.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# AGORA top-level build. See docs/adr/0001-build-and-layout.md.
# The core has no third-party dependencies so it builds offline on any
# C++20 GCC/Clang toolchain.
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(AGORA_WERROR "Treat compiler warnings as errors" OFF)
option(AGORA_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(AGORA_BUILD_TESTS "Build test executables" ON)
option(AGORA_BUILD_BENCHMARKS "Build benchmark executables" ON)

add_library(agora_warnings INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(agora_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow
    -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Woverloaded-virtual
    -Wimplicit-fallthrough)
  # -Wnull-dereference is deliberately omitted: with GCC 16 at -O3 it reports
  # false positives inside libstdc++'s own stl_tree.h (see ADR-0001).
  if(AGORA_WERROR)
    target_compile_options(agora_warnings INTERFACE -Werror)
  endif()
  # libstdc++ container bounds/precondition checks in debug builds.
  target_compile_definitions(agora_warnings INTERFACE $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
else()
  message(WARNING "AGORA is only tested with GCC and Clang; compiler '${CMAKE_CXX_COMPILER_ID}' is unsupported.")
endif()

if(AGORA_SANITIZE)
  if(WIN32)
    # MinGW GCC does not ship a working ASan/UBSan runtime. Record, don't hide.
    message(FATAL_ERROR "AGORA_SANITIZE is unsupported on this Windows/MinGW toolchain. See IMPLEMENTATION_STATUS.md.")
  endif()
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

# Build provenance, embedded in benchmark output so results can be traced.
string(TOUPPER "${CMAKE_BUILD_TYPE}" AGORA_BUILD_TYPE_UPPER)
set(AGORA_EFFECTIVE_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${AGORA_BUILD_TYPE_UPPER}}")
string(STRIP "${AGORA_EFFECTIVE_FLAGS}" AGORA_EFFECTIVE_FLAGS)

# MinGW: link the GCC runtime statically. Otherwise each executable loads
# whichever libstdc++-6.dll comes first on PATH (e.g. Git's older copy), which
# fails with 0xC0000139 (entry point not found) or, worse, silently mixes ABIs.
if(MINGW)
  add_link_options(-static-libgcc -static-libstdc++ -static)
endif()

add_subdirectory(core)
add_subdirectory(reference)
add_subdirectory(venue)
add_subdirectory(book)
add_subdirectory(replay)
add_subdirectory(feed)
add_subdirectory(tools)

if(AGORA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(AGORA_BUILD_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()
