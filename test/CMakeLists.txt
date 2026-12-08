cmake_minimum_required(VERSION 4.0.0)

include(FetchContent)

FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG v3.5.2
  GIT_SHALLOW ON
)
FetchContent_MakeAvailable(Catch2)

# The URI identity layer and the design-stage data model API are both covered.
# Manager loading, recipe evaluation, and asset-data publication are not
# implemented yet, so their tests are contract and bookkeeping checks only.
add_executable(
  cyberverse_resource_tests
  kind_test.cpp
  resource_model_test.cpp
  uri_test.cpp
)
target_link_libraries(
  cyberverse_resource_tests
  PRIVATE
  cyberverse::resource::static_lib
  Catch2::Catch2WithMain
)

# The data model must not require RTTI: asset_data::cast() is a kind tag check,
# not a dynamic_cast. Build a compile-only OBJECT library with RTTI disabled so
# the public headers are verified in that configuration. An OBJECT library has
# no link step, so the probe needs no main.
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
