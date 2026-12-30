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
 * including the umbrella header, creating a shared owner, casting it back,
 * and building a typed shared handle all compile
 * without `dynamic_cast` or `typeid`.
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

namespace rtti_free_probe {

/**
 * @brief Exercise the factory and the typed cast without RTTI.
 *
 * @return The stored vertex count, or zero when the cast failed
 */
[[nodiscard]] int probe() {
  auto owner = cyberverse::resource::make_shared_handle(std::make_shared<mesh_impl>(mesh_impl{ .vertex_count = 1 }));

  const auto* typed = owner.owner()->cast<mesh_impl>();
  using params_type = cyberverse::resource::desc::producer_params;
  params_type params{ params_impl{ .format = 3 } };
  const params_type copy = params;
  const auto* decoded = copy.as<params_impl>();
  const params_type source =
      params_type::from_source(cyberverse::resource::desc::recipe_format::json, R"({"format":4})");
  const bool source_ok = source.state() == params_type::value_state::source;
  return (typed != nullptr ? typed->vertex_count : 0) + (owner ? owner->vertex_count : 0) +
         (decoded != nullptr ? decoded->format : 0) + (source_ok ? 1 : 0);
}

} // namespace rtti_free_probe
