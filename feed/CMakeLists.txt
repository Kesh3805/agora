add_library(agora_feed STATIC src/market_data.cpp src/mold.cpp src/reconstructor.cpp src/handler.cpp src/capture.cpp
  src/itch.cpp)
add_library(agora::feed ALIAS agora_feed)
target_include_directories(agora_feed PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(agora_feed PUBLIC agora_core PRIVATE agora_warnings)
