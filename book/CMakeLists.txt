add_library(agora_book INTERFACE)
add_library(agora::book ALIAS agora_book)
target_include_directories(agora_book INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(agora_book INTERFACE agora_venue agora_core)
