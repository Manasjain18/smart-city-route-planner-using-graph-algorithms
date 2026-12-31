cmake_minimum_required(VERSION 3.25)
project(SmartCityRoutePlanner VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ROUTER_BUILD_TESTS "Build the tests (needs GoogleTest)" ON)
option(ROUTER_BUILD_BENCHMARKS "Build the benchmark" ON)
option(ROUTER_BUILD_OSM "Build the OpenStreetMap graph builder (needs libosmium)" ON)
option(ROUTER_BUILD_SERVER "Build the HTTP server (needs cpp-httplib and nlohmann-json; POSIX)" ON)
option(ROUTER_BUILD_FUZZERS "Build the libFuzzer targets (Clang only)" OFF)
option(ROUTER_WERROR "Treat compiler warnings as errors" OFF)
set(ROUTER_SANITIZE "" CACHE STRING "Value for -fsanitize=, e.g. address,undefined or thread")

# Warning and sanitizer settings shared by every target in this project.
add_library(router_options INTERFACE)
if(MSVC)
  target_compile_options(router_options INTERFACE /W4 /permissive-
    $<$<BOOL:${ROUTER_WERROR}>:/WX>)
else()
  target_compile_options(router_options INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast
    -Wnon-virtual-dtor $<$<BOOL:${ROUTER_WERROR}>:-Werror>)
endif()
if(ROUTER_SANITIZE)
  target_compile_options(router_options INTERFACE
    -fsanitize=${ROUTER_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(router_options INTERFACE -fsanitize=${ROUTER_SANITIZE})
endif()

# The engine: graph and algorithms. No file formats, no user interface.
add_library(router_core
  src/closures.cpp
  src/engine.cpp
  src/geo.cpp
  src/graph.cpp
  src/graph_ops.cpp
  src/landmarks.cpp
  src/road_index.cpp
  src/road_network.cpp
  src/search.cpp
  src/straight_line.cpp)
target_include_directories(router_core PUBLIC include)
target_link_libraries(router_core PRIVATE router_options)

# Reading and writing graphs.
add_library(router_io
  src/road_rules.cpp src/serialization.cpp src/text_import.cpp src/validate.cpp)
target_link_libraries(router_io PUBLIC router_core PRIVATE router_options)

# Generated test data, kept apart so nothing mistakes it for real roads.
add_library(router_synthetic src/synthetic.cpp)
target_link_libraries(router_synthetic PUBLIC router_core PRIVATE router_options)

add_executable(router_cli app/router_cli.cpp)
target_link_libraries(router_cli PRIVATE router_io router_synthetic router_options)

if(ROUTER_BUILD_OSM)
  # The offline builder. libosmium never reaches the server.
  find_path(OSMIUM_INCLUDE_DIR osmium/io/any_input.hpp REQUIRED)
  find_package(ZLIB REQUIRED)
  find_package(BZip2 REQUIRED)
  find_package(EXPAT REQUIRED)
  find_package(Threads REQUIRED)
  add_library(router_osm src/osm_import.cpp)
  target_include_directories(router_osm SYSTEM PRIVATE ${OSMIUM_INCLUDE_DIR})
  target_link_libraries(router_osm PUBLIC router_io
    PRIVATE router_options ZLIB::ZLIB BZip2::BZip2 EXPAT::EXPAT Threads::Threads)
  add_executable(router_build app/router_build.cpp)
  target_link_libraries(router_build PRIVATE router_osm router_io router_options)
endif()

if(ROUTER_BUILD_SERVER)
  find_package(nlohmann_json REQUIRED)
  find_library(HTTPLIB_LIBRARY cpp-httplib REQUIRED)
  find_path(HTTPLIB_INCLUDE_DIR httplib.h REQUIRED)
  find_package(Threads REQUIRED)
  add_library(router_service src/service.cpp)
  target_link_libraries(router_service PUBLIC router_io
    PRIVATE router_options nlohmann_json::nlohmann_json)
  add_executable(router_server app/router_server.cpp)
  target_include_directories(router_server SYSTEM PRIVATE ${HTTPLIB_INCLUDE_DIR})
  target_link_libraries(router_server PRIVATE
    router_service router_options ${HTTPLIB_LIBRARY} Threads::Threads)
endif()

if(ROUTER_BUILD_BENCHMARKS)
  add_executable(router_bench benchmarks/bench_routing.cpp)
  target_link_libraries(router_bench PRIVATE router_core router_synthetic router_options)
  add_executable(router_bench_graph benchmarks/bench_graph.cpp)
  target_link_libraries(router_bench_graph PRIVATE
    router_io router_synthetic router_options)
endif()

if(ROUTER_BUILD_FUZZERS)
  foreach(target fuzz_graph_file fuzz_text_graph)
    add_executable(${target} fuzz/${target}.cpp)
    target_link_libraries(${target} PRIVATE router_io router_options)
    target_link_options(${target} PRIVATE -fsanitize=fuzzer)
  endforeach()
endif()

if(ROUTER_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
