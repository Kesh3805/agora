add_library(agora_test_main STATIC framework/main.cpp)
target_include_directories(agora_test_main PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(agora_test_main PRIVATE agora_warnings)

function(agora_test name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE agora_test_main agora_feed agora_replay agora_reference agora_book agora_venue agora_core agora_warnings)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

agora_test(agora_unit_tests unit/test_core.cpp unit/test_book_structures.cpp
  unit/test_traces_ref.cpp unit/test_traces_pool_sparse.cpp unit/test_traces_pool_dense.cpp
  unit/test_traces_pool_hashed.cpp unit/test_sequenced_idempotency.cpp
  unit/test_codec.cpp unit/test_frame.cpp unit/test_exchange_state.cpp)
agora_test(agora_oracle_tests oracle/test_equivalence.cpp)
agora_test(agora_property_tests property/test_properties.cpp)
agora_test(agora_replay_tests replay/test_journal_format.cpp replay/test_recovery.cpp
  replay/test_directory.cpp replay/test_snapshot.cpp)

agora_test(agora_feed_tests feed/test_feed.cpp feed/test_itch.cpp feed/test_books.cpp)

# The trace of lesson 4: fails if an undamaged feed ever shows a wrong book.
add_test(NAME agora_feed_trace COMMAND agora_feed_trace)

# The committed datasets match their manifests, and generate to the same bytes
# on every platform.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME agora_dataset_fixtures COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/scripts/dataset.py verify
    ${CMAKE_SOURCE_DIR}/fixtures/synthetic/w1-small ${CMAKE_SOURCE_DIR}/fixtures/synthetic/w4-small
    --tool $<TARGET_FILE:agora_feed_tool>)
else()
  message(WARNING "Python 3 not found: the dataset fixtures are not checked.")
endif()

# Own main(): it starts itself again as the child process that gets killed.
add_executable(agora_kill_tests replay/test_kill.cpp)
target_include_directories(agora_kill_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(agora_kill_tests PRIVATE agora_replay agora_book agora_venue agora_core agora_warnings)
add_test(NAME agora_kill_tests COMMAND agora_kill_tests)
set_tests_properties(agora_kill_tests PROPERTIES TIMEOUT 180)
