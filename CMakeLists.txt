cmake_minimum_required(VERSION 4.0.0)
project(cyberverse_resource CXX)

option(CYBERVERSE_RESOURCE_BUILD_TESTS "Build unit test cases" ON)
option(CYBERVERSE_RESOURCE_BUILD_BENCHMARKS "Build benchmarks" OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/engine_dep_runtime.cmake")
resolve_engine_dep_runtime()

add_subdirectory(src)

if(CYBERVERSE_RESOURCE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(test)
endif()

if(CYBERVERSE_RESOURCE_BUILD_BENCHMARKS)
  add_subdirectory(benchmark)
endif()
