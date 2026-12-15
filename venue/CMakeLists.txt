add_library(agora_venue INTERFACE)
add_library(agora::venue ALIAS agora_venue)
target_include_directories(agora_venue INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(agora_venue INTERFACE agora_core)
