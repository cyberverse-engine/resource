/**
 * @file rtti_free_compile.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Compile-only probe that the public resource data model needs no RTTI
 * @version 0.4
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 * This translation unit is built as an OBJECT library with RTTI disabled
 * (`-fno-rtti` / `/GR-`). It deliberately has no `main`: the point is that
 * including the umbrella header, registering a kind implementation, creating
 * asset data through the factory, and casting it back all compile without
 * `dynamic_cast` or `typeid`.
 */
#include <memory>

#include "cyberverse/resource.hpp"

namespace rtti_free_probe {

struct mesh_impl {
  int vertex_count = 0;
};

struct params_impl {
  int format = 0;
};

} // namespace rtti_free_probe

namespace cyberverse {
namespace resource {

template <>
struct asset_data_impl_type<kind::mesh> {
  using type = rtti_free_probe::mesh_impl;
};

} // namespace resource
} // namespace cyberverse

namespace rtti_free_probe {

/**
 * @brief Exercise the factory and the typed cast without RTTI.
 *
 * @return The stored vertex count, or zero when the cast failed
 */
[[nodiscard]] int probe() {
  auto object = cyberverse::resource::make_asset_data<cyberverse::resource::kind::mesh>(
      cyberverse::resource::create_kind::manual, 0, mesh_impl{ .vertex_count = 1 });

  const auto* typed = object->cast<cyberverse::resource::kind::mesh>();
  using params_type = cyberverse::resource::desc::producer_params;
  params_type params{ params_impl{ .format = 3 } };
  const params_type copy = params;
  const auto* decoded = copy.as<params_impl>();
  const params_type source =
      params_type::from_source(cyberverse::resource::desc::recipe_format::json, R"({"format":4})");
  const bool source_ok = source.state() == params_type::value_state::source;
  return (typed != nullptr ? typed->vertex_count : 0) + (decoded != nullptr ? decoded->format : 0) +
         (source_ok ? 1 : 0);
}

} // namespace rtti_free_probe
