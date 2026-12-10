cmake_minimum_required(VERSION 4.0.0)

add_library(cyberverse_resource_static_lib STATIC)
add_library(cyberverse::resource::static_lib ALIAS cyberverse_resource_static_lib)

target_include_directories(cyberverse_resource_static_lib PUBLIC ../src)

# URI layer plus the design-stage data model API. `detail/asset_slot` is
# internal; `asset_data` is the immutable typed value, `asset_lease` is the
# multi-URI demand lease, `manager.cpp` holds the manager
# acquire/observation code, `asset_lease.cpp` the lease bookkeeping,
# `asset_set.cpp` the demand tracking and snapshot publisher, and
# `detail/asset_slot_set.cpp` the internal slot storage.
# `detail/recipe_definition.cpp` holds the recipe-definition normalization,
# `detail/load_plan.cpp` the load-plan validation, and `detail/recipe_graph.cpp`
# the node/edge graph maintenance. `detail/load_coordinator.cpp` holds queueing, claims
# admission, job submission, cancellation, and commit; `detail/load_executor.cpp`
# holds the wavefront producer execution. Node erasure (`erase_node`) is still
# declared on the internal base but not implemented; dependency-closure
# extraction (`build_sub_graph`) and subgraph merge (`merge_sub_graph`) are
# implemented. The acquire-driven background load and reaping are still
# placeholders.
# runtime supplies execution::handle and stdexec; the detail producer interface
# directly names stdexec::task, but resource still does not use scope_handle.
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
  cyberverse/resource/producer_base.hpp
  cyberverse/resource/recipe_desc.hpp
  cyberverse/resource/detail/asset_slot_set.hpp
  cyberverse/resource/detail/load_claims.hpp
  cyberverse/resource/detail/load_coordinator.hpp
  cyberverse/resource/detail/load_executor.hpp
  cyberverse/resource/detail/load_job.hpp
  cyberverse/resource/detail/load_plan.hpp
  cyberverse/resource/detail/load_plan_build.hpp
  cyberverse/resource/detail/load_request.hpp
  cyberverse/resource/detail/producer_registry.hpp
  cyberverse/resource/detail/recipe_node.hpp
  cyberverse/resource/detail/recipe_definition.hpp
  cyberverse/resource/detail/recipe_graph.hpp
  cyberverse/resource/uno.hpp
  cyberverse/resource/uri.hpp
  cyberverse/resource/uri_literal.hpp
  cyberverse/resource/version.hpp
)

# The URI layer needs the registry/parser and the kind/URI stream operators;
# manager.cpp, asset_lease.cpp, asset_set.cpp, detail/load_claims.cpp,
# detail/load_coordinator.cpp, detail/load_plan_build.cpp,
# detail/load_plan.cpp, detail/producer_registry.cpp, detail/recipe_definition.cpp,
# and detail/recipe_graph.cpp hold the out-of-line data-model code.
set(
  SOURCE_FILES
  cyberverse/resource/asset_lease.cpp
  cyberverse/resource/detail/asset_slot_set.cpp
  cyberverse/resource/detail/load_claims.cpp
  cyberverse/resource/detail/load_coordinator.cpp
  cyberverse/resource/detail/load_executor.cpp
  cyberverse/resource/detail/load_plan_build.cpp
  cyberverse/resource/asset_set.cpp
  cyberverse/resource/error.cpp
  cyberverse/resource/io.cpp
  cyberverse/resource/detail/producer_registry.cpp
  cyberverse/resource/manager.cpp
  cyberverse/resource/detail/recipe_graph.cpp
  cyberverse/resource/detail/load_plan.cpp
  cyberverse/resource/detail/recipe_definition.cpp
  cyberverse/resource/uri.cpp
)

target_sources(cyberverse_resource_static_lib PUBLIC ${HEADER_FILES})
target_sources(cyberverse_resource_static_lib PRIVATE ${SOURCE_FILES})

find_package(Threads REQUIRED)
# The data model returns typed runtime::execution::handle values, so runtime is
# a real public dependency. Runtime resolves its own dependencies (stdexec) and
# is resolved by cmake/engine_dep_runtime.cmake.
target_link_libraries(cyberverse_resource_static_lib PUBLIC Threads::Threads cyberverse::runtime::static_lib)
