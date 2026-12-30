cmake_minimum_required(VERSION 4.0.0)

add_library(cyberverse_resource_static_lib STATIC)
add_library(cyberverse::resource::static_lib ALIAS cyberverse_resource_static_lib)

target_include_directories(cyberverse_resource_static_lib PUBLIC ../src)

# URI layer plus the data model API. `manager.cpp` holds the manager load/anchor code, and
# `detail/slot_table.cpp` owns the slot registry.
# `detail/recipe_definition.cpp` holds the recipe-definition normalization,
# `detail/load_plan.cpp` the load-plan validation, and `detail/recipe_graph.cpp`
# the node/edge graph maintenance. `detail/load_coordinator.cpp` holds queueing, claims
# admission, job submission, cancellation, and commit; `detail/load_executor.cpp`
# holds the wavefront producer execution. Node erasure (`erase_node`) is still
# declared on the internal base but not implemented; dependency-closure
# extraction (`build_sub_graph`) and subgraph merge (`merge_sub_graph`) are
# implemented for update and load-only requests; slot reaping is implemented,
# while reload requests remain placeholders.
# runtime supplies execution::handle and stdexec; the detail producer interface
# directly names stdexec::task, but resource still does not use scope_handle.
set(
  HEADER_FILES
  cyberverse/resource.hpp
  cyberverse/resource/anchor_handle.hpp
  cyberverse/resource/anchor_set.hpp
  cyberverse/resource/anchor_statistics.hpp
  cyberverse/resource/impl/cpu_buffer.hpp
  cyberverse/resource/detail/uri_syntax.hpp
  cyberverse/resource/detail/uri_parts.hpp
  cyberverse/resource/desc/format.hpp
  cyberverse/resource/desc/format_decoder.hpp
  cyberverse/resource/desc/format_error.hpp
  cyberverse/resource/desc/recipe.hpp
  cyberverse/resource/error.hpp
  cyberverse/resource/kind.hpp
  cyberverse/resource/manager.hpp
  cyberverse/resource/prefetch_set.hpp
  cyberverse/resource/producer_base.hpp
  cyberverse/resource/shared_handle.hpp
  cyberverse/resource/shared_owner.hpp
  cyberverse/resource/snapshot.hpp
  cyberverse/resource/types.hpp
  cyberverse/resource/detail/slot.hpp
  cyberverse/resource/detail/slot_table.hpp
  cyberverse/resource/detail/snapshot_data.hpp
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
  cyberverse/resource/uri.hpp
  cyberverse/resource/uri_literal.hpp
  cyberverse/resource/view.hpp
)

# The URI layer needs the registry/parser and the kind/URI stream operators;
# manager.cpp, detail/load_claims.cpp,
# detail/load_coordinator.cpp, detail/load_plan_build.cpp,
# detail/load_plan.cpp, detail/producer_registry.cpp, detail/recipe_definition.cpp,
# detail/recipe_graph.cpp, and desc/recipe.cpp hold the out-of-line data-model
# code. desc/recipe.cpp owns the producer-parameter source staging factory.
set(
  SOURCE_FILES
  cyberverse/resource/anchor_handle.cpp
  cyberverse/resource/anchor_set.cpp
  cyberverse/resource/detail/load_claims.cpp
  cyberverse/resource/detail/load_coordinator.cpp
  cyberverse/resource/detail/load_executor.cpp
  cyberverse/resource/detail/load_plan_build.cpp
  cyberverse/resource/desc/format_error.cpp
  cyberverse/resource/error.cpp
  cyberverse/resource/desc/recipe.cpp
  cyberverse/resource/detail/producer_registry.cpp
  cyberverse/resource/manager.cpp
  cyberverse/resource/prefetch_set.cpp
  cyberverse/resource/detail/slot_table.cpp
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

# Optional typed description-format decoder. The core library stays free of
# Boost; consumers that decode producer parameters link this target and all
# enabled format targets. Header-only: the decoder is a template over the
# producer's parameter type. Boost.Describe supplies the member descriptors.
if(CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER)
  add_library(cyberverse_resource_format_decoder INTERFACE)
  add_library(cyberverse::resource::format_decoder ALIAS cyberverse_resource_format_decoder)
  target_include_directories(
    cyberverse_resource_format_decoder
    INTERFACE
    "${PROJECT_BINARY_DIR}"
  )
  target_link_libraries(
    cyberverse_resource_format_decoder
    INTERFACE
    cyberverse::resource::static_lib
    ${CYBERVERSE_BOOST_HEADERS}
  )
endif()

if(CYBERVERSE_RESOURCE_WITH_JSON)
  # Shared, Boost-free import diagnostics. Format adapters link this target so
  # JSON/YAML/XML imports report through one error category and result type.
  add_library(
    cyberverse_resource_format_import
    STATIC
    cyberverse/resource/desc/format/recipe_import.cpp
    cyberverse/resource/desc/format/recipe_import.hpp
  )
  add_library(cyberverse::resource::format_import ALIAS cyberverse_resource_format_import)
  target_link_libraries(
    cyberverse_resource_format_import
    PUBLIC
    cyberverse::resource::static_lib
  )

  # Header-only JSON reader used by the typed decoder. It carries Boost.JSON as
  # a public dependency because params_decoder<T> instantiates json_reader.
  add_library(cyberverse_resource_format_json INTERFACE)
  add_library(cyberverse::resource::format_json ALIAS cyberverse_resource_format_json)
  target_link_libraries(
    cyberverse_resource_format_json
    INTERFACE
    cyberverse::resource::format_decoder
    Boost::json
  )

  # JSON recipe adapter: whole-document parsing and file/string/stream entry
  # points. Only consumers that import JSON link this target.
  add_library(
    cyberverse_resource_recipe_json
    STATIC
    cyberverse/resource/desc/format/json/described_json.hpp
    cyberverse/resource/desc/format/json/described_recipe.hpp
    cyberverse/resource/desc/format/json/recipe_json.cpp
    cyberverse/resource/desc/format/json/recipe_json.hpp
    cyberverse/resource/desc/format/json/json_reader.hpp
  )
  add_library(cyberverse::resource::recipe_json ALIAS cyberverse_resource_recipe_json)
  target_link_libraries(
    cyberverse_resource_recipe_json
    PUBLIC
    cyberverse::resource::format_json
    cyberverse::resource::format_import
  )
endif()
