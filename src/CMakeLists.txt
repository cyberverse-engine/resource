cmake_minimum_required(VERSION 4.0.0)

add_library(cyberverse_resource_static_lib STATIC)
add_library(cyberverse::resource::static_lib ALIAS cyberverse_resource_static_lib)

target_include_directories(cyberverse_resource_static_lib PUBLIC ../src)

# URI layer plus the design-stage data model API. `detail/asset_slot` is
# internal; `asset_data` is the immutable typed value, `asset_lease` is the
# multi-URI demand lease, `manager.cpp` holds the manager
# acquire/observation code, `asset_lease.cpp` the lease bookkeeping,
# `asset_set.cpp` the demand tracking and snapshot publisher, and
# `recipe.cpp` the dependency-edge/revision propagation. Loading, recipe
# evaluation, and asset-data publication are still placeholders.
# runtime supplies execution::handle, returned by manager::acquire and
# asset_set::acquire; resource no longer references stdexec tasks or
# scope_handle directly.
set(
  HEADER_FILES
  cyberverse/resource.hpp
  cyberverse/resource/asset_data.hpp
  cyberverse/resource/asset_lease.hpp
  cyberverse/resource/asset_set.hpp
  cyberverse/resource/detail/asset_slot.hpp
  cyberverse/resource/detail/uri_syntax.hpp
  cyberverse/resource/error.hpp
  cyberverse/resource/kind.hpp
  cyberverse/resource/manager.hpp
  cyberverse/resource/recipe.hpp
  cyberverse/resource/uno.hpp
  cyberverse/resource/uri.hpp
  cyberverse/resource/uri_literal.hpp
  cyberverse/resource/version.hpp
)

# The URI layer needs the registry/parser and the kind/URI stream operators;
# manager.cpp, asset_lease.cpp, asset_set.cpp, and recipe.cpp hold the
# out-of-line data-model code.
set(
  SOURCE_FILES
  cyberverse/resource/asset_lease.cpp
  cyberverse/resource/asset_set.cpp
  cyberverse/resource/error.cpp
  cyberverse/resource/io.cpp
  cyberverse/resource/manager.cpp
  cyberverse/resource/recipe.cpp
  cyberverse/resource/uri.cpp
)

target_sources(cyberverse_resource_static_lib PUBLIC ${HEADER_FILES})
target_sources(cyberverse_resource_static_lib PRIVATE ${SOURCE_FILES})

find_package(Threads REQUIRED)
# The data model returns runtime::execution::handle from acquire, so runtime is
# a real public dependency. Runtime resolves its own dependencies (stdexec) and
# is resolved by cmake/engine_dep_runtime.cmake.
target_link_libraries(cyberverse_resource_static_lib PUBLIC Threads::Threads cyberverse::runtime::static_lib)
