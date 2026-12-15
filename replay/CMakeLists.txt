add_library(agora_replay STATIC src/frame.cpp src/journal_format.cpp src/replayer.cpp)
add_library(agora::replay ALIAS agora_replay)
target_include_directories(agora_replay PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(agora_replay PUBLIC agora_venue agora_core PRIVATE agora_warnings)
