add_library(agora_reference STATIC src/ref_book.cpp)
add_library(agora::reference ALIAS agora_reference)
target_include_directories(agora_reference PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(agora_reference PUBLIC agora_venue agora_core PRIVATE agora_warnings)
