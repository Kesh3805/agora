add_executable(agora_bench_w0 w0_crossing_pairs.cpp)
target_link_libraries(agora_bench_w0 PRIVATE agora_reference agora_venue agora_core agora_warnings)
target_compile_definitions(agora_bench_w0 PRIVATE
  AGORA_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  AGORA_CXX_FLAGS="${AGORA_EFFECTIVE_FLAGS}"
  AGORA_COMPILER_ID="${CMAKE_CXX_COMPILER_ID}"
  AGORA_COMPILER_VERSION="${CMAKE_CXX_COMPILER_VERSION}")

add_executable(agora_bench agora_bench.cpp)
target_link_libraries(agora_bench PRIVATE agora_book agora_reference agora_venue agora_core agora_warnings)
target_compile_definitions(agora_bench PRIVATE
  AGORA_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  AGORA_CXX_FLAGS="${AGORA_EFFECTIVE_FLAGS}"
  AGORA_COMPILER_ID="${CMAKE_CXX_COMPILER_ID}"
  AGORA_COMPILER_VERSION="${CMAKE_CXX_COMPILER_VERSION}")

add_executable(agora_journal_bench journal_bench.cpp)
target_link_libraries(agora_journal_bench PRIVATE agora_replay agora_book agora_reference agora_venue agora_core agora_warnings)
target_compile_definitions(agora_journal_bench PRIVATE
  AGORA_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  AGORA_CXX_FLAGS="${AGORA_EFFECTIVE_FLAGS}"
  AGORA_COMPILER_ID="${CMAKE_CXX_COMPILER_ID}"
  AGORA_COMPILER_VERSION="${CMAKE_CXX_COMPILER_VERSION}")
