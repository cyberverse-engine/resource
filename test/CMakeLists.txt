cmake_minimum_required(VERSION 4.0.0)

include(FetchContent)

FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG v3.5.2
  GIT_SHALLOW ON
)
FetchContent_MakeAvailable(Catch2)

# The URI identity layer, data model, typed description decoder, JSON importer,
# manager recipe loading, wavefront producer execution,
# publication/generation, cancellation, and progress are covered by the tests
# below. Decoder/importer sources are added only when their optional targets
# are enabled.
set(CYBERVERSE_RESOURCE_TEST_SOURCES
  anchor_test.cpp
  kind_test.cpp
  load_executor_test.cpp
  resource_model_test.cpp
  shared_owner_test.cpp
  uri_test.cpp
)

if(CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER)
  list(APPEND CYBERVERSE_RESOURCE_TEST_SOURCES format_decoder_test.cpp)
endif()

if(CYBERVERSE_RESOURCE_WITH_JSON)
  list(APPEND CYBERVERSE_RESOURCE_TEST_SOURCES recipe_json_test.cpp resource_flow_test.cpp)
endif()

add_executable(
  cyberverse_resource_tests
  ${CYBERVERSE_RESOURCE_TEST_SOURCES}
)
target_link_libraries(
  cyberverse_resource_tests
  PRIVATE
  cyberverse::resource::static_lib
  Catch2::Catch2WithMain
)

if(CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER)
  target_link_libraries(cyberverse_resource_tests PRIVATE cyberverse::resource::format_decoder)
endif()

if(CYBERVERSE_RESOURCE_WITH_JSON)
  target_link_libraries(cyberverse_resource_tests PRIVATE cyberverse::resource::recipe_json)
endif()

# Closing the process-wide scheduler is irreversible. Keep this lifecycle test
# in its own executable so it cannot affect the main test process.
add_executable(
  cyberverse_resource_lifecycle_tests
  manager_lifecycle_test.cpp
)
target_link_libraries(
  cyberverse_resource_lifecycle_tests
  PRIVATE
  cyberverse::resource::static_lib
  Catch2::Catch2WithMain
)

# The data model must not require RTTI: shared_owner's
# typed access check a type token, not dynamic_cast. Build a compile-only OBJECT
# library with RTTI disabled so the public headers are verified in that
# configuration. An OBJECT library has no link step, so the probe needs no main.
add_library(cyberverse_resource_rtti_free_probe OBJECT rtti_free_compile.cpp)
target_link_libraries(cyberverse_resource_rtti_free_probe PRIVATE cyberverse::resource::static_lib)
if(MSVC)
  target_compile_options(cyberverse_resource_rtti_free_probe PRIVATE /GR-)
else()
  target_compile_options(cyberverse_resource_rtti_free_probe PRIVATE -fno-rtti)
endif()

list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(Catch)
catch_discover_tests(cyberverse_resource_tests PROPERTIES SKIP_RETURN_CODE 4)
catch_discover_tests(cyberverse_resource_lifecycle_tests PROPERTIES SKIP_RETURN_CODE 4)

# The invalid literal must fail to compile. -fsyntax-only avoids producing an
# object; WILL_FAIL makes the compiler's non-zero exit a passing CTest result.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  add_test(
    NAME uri_literal_compile_fail
    COMMAND
      ${CMAKE_CXX_COMPILER}
      -std=c++23
      -fsyntax-only
      -I${CMAKE_CURRENT_SOURCE_DIR}/../src
      ${CMAKE_CURRENT_SOURCE_DIR}/uri_literal_invalid.cpp
  )
  set_tests_properties(uri_literal_compile_fail PROPERTIES WILL_FAIL TRUE)
endif()
