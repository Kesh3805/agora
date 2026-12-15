add_library(agora_core STATIC
  src/instrument.cpp
  src/command.cpp
  src/event.cpp
  src/snapshot.cpp
  src/canonical.cpp
  src/auditor.cpp)
add_library(agora::core ALIAS agora_core)
target_include_directories(agora_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(agora_core PRIVATE agora_warnings)
target_compile_features(agora_core PUBLIC cxx_std_20)
