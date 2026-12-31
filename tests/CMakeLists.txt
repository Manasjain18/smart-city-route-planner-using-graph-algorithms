find_package(GTest REQUIRED)
find_package(Threads REQUIRED)
include(GoogleTest)

add_executable(router_tests
  test_concurrency.cpp
  test_differential.cpp
  test_graph.cpp
  test_graph_ops.cpp
  test_io.cpp
  test_landmarks.cpp
  test_road_index.cpp
  test_roads.cpp
  test_road_rules.cpp
  test_search.cpp)
target_link_libraries(router_tests PRIVATE
  router_io router_synthetic router_options GTest::gtest_main Threads::Threads)
if(ROUTER_BUILD_OSM)
  target_sources(router_tests PRIVATE test_osm.cpp)
  target_link_libraries(router_tests PRIVATE router_osm)
endif()
if(ROUTER_BUILD_SERVER)
  find_package(nlohmann_json REQUIRED)
  target_sources(router_tests PRIVATE test_service.cpp)
  target_link_libraries(router_tests PRIVATE router_service nlohmann_json::nlohmann_json)
endif()
gtest_discover_tests(router_tests)

# Compare the C++ builder with the Python counting script, if it can run here.
find_package(Python3 COMPONENTS Interpreter)
if(ROUTER_BUILD_OSM AND Python3_FOUND)
  execute_process(COMMAND ${Python3_EXECUTABLE} -c "import osmium, numpy, scipy"
    RESULT_VARIABLE missing OUTPUT_QUIET ERROR_QUIET)
  if(missing EQUAL 0)
    add_test(NAME builder_matches_count_script
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/crosscheck_count.py
        $<TARGET_FILE:router_build> ${PROJECT_SOURCE_DIR}/tools/count_tier_a.py
        ${CMAKE_CURRENT_BINARY_DIR}/crosscheck)
  else()
    message(WARNING "osmium, numpy or scipy missing: the builder cross-check is not run")
  endif()
endif()

if(ROUTER_BUILD_SERVER AND Python3_FOUND)
  add_test(NAME server_over_sockets
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/server_test.py
      $<TARGET_FILE:router_cli> $<TARGET_FILE:router_server>
      ${PROJECT_SOURCE_DIR}/examples/tiny_city.txt ${CMAKE_CURRENT_BINARY_DIR}/server_test)
  set_tests_properties(server_over_sockets PROPERTIES TIMEOUT 120)
endif()

add_test(NAME cli_end_to_end
  COMMAND ${CMAKE_COMMAND}
    -DCLI=$<TARGET_FILE:router_cli>
    -DEXAMPLE=${PROJECT_SOURCE_DIR}/examples/tiny_city.txt
    -DWORK=${CMAKE_CURRENT_BINARY_DIR}/cli_test
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_test.cmake)
