cmake_minimum_required(VERSION 4.0.0)
project(cyberverse_resource CXX)

option(CYBERVERSE_RESOURCE_BUILD_TESTS "Build unit test cases" ON)
option(CYBERVERSE_RESOURCE_BUILD_BENCHMARKS "Build benchmarks" OFF)
option(CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER "Build the Boost.Describe typed description decoder" ON)
option(CYBERVERSE_RESOURCE_WITH_JSON "Build the Boost.JSON description format reader and recipe importer" ON)

if(CYBERVERSE_RESOURCE_WITH_JSON AND NOT CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER)
  message(FATAL_ERROR "CYBERVERSE_RESOURCE_WITH_JSON requires CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER")
endif()

if(CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER OR CYBERVERSE_RESOURCE_WITH_JSON)
  if(CYBERVERSE_RESOURCE_WITH_JSON)
    find_package(Boost CONFIG REQUIRED COMPONENTS json)
  else()
    find_package(Boost CONFIG REQUIRED)
  endif()

  if(TARGET Boost::headers)
    set(CYBERVERSE_BOOST_HEADERS Boost::headers)
  elseif(TARGET Boost::boost)
    set(CYBERVERSE_BOOST_HEADERS Boost::boost)
  else()
    message(FATAL_ERROR "Boost was found but provides neither Boost::headers nor Boost::boost")
  endif()

  if(CYBERVERSE_RESOURCE_WITH_JSON AND NOT TARGET Boost::json)
    message(FATAL_ERROR "CYBERVERSE_RESOURCE_WITH_JSON requires the Boost::json CMake target")
  endif()
else()
  set(CYBERVERSE_BOOST_HEADERS "")
endif()

if(CYBERVERSE_RESOURCE_WITH_JSON)
  set(CYBERVERSE_RESOURCE_HAS_JSON 1)
else()
  set(CYBERVERSE_RESOURCE_HAS_JSON 0)
endif()
# YAML and XML adapters are not implemented yet; the enum and switch remain
# append-only extension points.
set(CYBERVERSE_RESOURCE_HAS_YAML 0)
set(CYBERVERSE_RESOURCE_HAS_XML 0)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cyberverse/resource/desc")
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/format_config.hpp.in"
  "${CMAKE_CURRENT_BINARY_DIR}/cyberverse/resource/desc/format_config.hpp"
  @ONLY
)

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
