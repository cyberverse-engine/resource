/**
 * @file kind.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Resource kind catalog
 * @version 0.3
 * @date 2026-12-06
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <iterator>
#include <optional>
#include <ostream>
#include <string_view>

namespace cyberverse {
namespace resource {

/**
 * @brief Kind of resource named by a URI
 *
 * The enumerators are split into groups:
 * - engine hand-off kinds (`shader_binding_layout`, `texture`, `cpu_buffer`,
 *   `gpu_buffer`). `cpu_buffer` is owned by this library; GPU-backed kinds are
 *   implemented by render-core;
 * - the general game-asset catalog (`mesh` through `binary`).
 * - pipeline kinds appended after the general catalog (`graphics_pipeline`,
 *   `compute_pipeline`) so the two pipeline types have distinct resource kinds.
 *
 * The catalog has no reserved numeric gap. `undefined` is not a resource kind;
 * the URI parser rejects it. `kind_from_string` still resolves the name
 * `"undefined"` so tooling can round-trip every enumerator. New enumerators are
 * appended to the end from this point forward; the retired name `pso` is not
 * accepted.
 */
enum class kind {
  /** @brief Undefined kind */
  undefined = 0,
  /** @brief Shader resource binding layout */
  shader_binding_layout,
  /** @brief Texture or image asset */
  texture,
  /** @brief CPU-side buffer */
  cpu_buffer,
  /** @brief GPU-side buffer */
  gpu_buffer,
  /** @brief Mesh geometry */
  mesh,
  /** @brief Material description */
  material,
  /** @brief Shader source or bytecode */
  shader,
  /** @brief Audio clip */
  audio,
  /** @brief Scene description */
  scene,
  /** @brief Animation clip or timeline */
  animation,
  /** @brief Font asset */
  font,
  /** @brief Script source or bytecode */
  script,
  /** @brief Configuration data */
  config,
  /** @brief Text asset */
  text,
  /** @brief Opaque binary blob */
  binary,
  /** @brief Graphics pipeline state object */
  graphics_pipeline,
  /** @brief Compute pipeline state object */
  compute_pipeline,
};

/**
 * @brief Every enumerator, ordered by value.
 *
 * The array includes `undefined` so tooling can enumerate the whole catalog.
 * Use `is_valid` to filter it down to resource kinds.
 */
inline constexpr kind all_kinds[] = {
  kind::undefined,
  kind::shader_binding_layout,
  kind::texture,
  kind::cpu_buffer,
  kind::gpu_buffer,
  kind::mesh,
  kind::material,
  kind::shader,
  kind::audio,
  kind::scene,
  kind::animation,
  kind::font,
  kind::script,
  kind::config,
  kind::text,
  kind::binary,
  kind::graphics_pipeline,
  kind::compute_pipeline,
};

/** @brief Number of enumerators in `all_kinds`. */
inline constexpr std::size_t kind_count = std::size(all_kinds);

/**
 * @brief Whether a value names a real resource kind.
 *
 * @param value Kind to test
 * @return True for every enumerator except `undefined` and out-of-range values
 */
[[nodiscard]] constexpr bool is_valid(kind value) noexcept {
  return value >= kind::shader_binding_layout && value <= kind::compute_pipeline;
}

/**
 * @brief Canonical lower-case name of a resource kind.
 *
 * @param value Kind to name
 * @return Canonical name, or `"undefined"` for `undefined` and unknown values
 */
[[nodiscard]] constexpr std::string_view to_string(kind value) noexcept {
  switch (value) {
  case kind::shader_binding_layout:
    return "shader_binding_layout";
  case kind::texture:
    return "texture";
  case kind::cpu_buffer:
    return "cpu_buffer";
  case kind::gpu_buffer:
    return "gpu_buffer";
  case kind::mesh:
    return "mesh";
  case kind::material:
    return "material";
  case kind::shader:
    return "shader";
  case kind::audio:
    return "audio";
  case kind::scene:
    return "scene";
  case kind::animation:
    return "animation";
  case kind::font:
    return "font";
  case kind::script:
    return "script";
  case kind::config:
    return "config";
  case kind::text:
    return "text";
  case kind::binary:
    return "binary";
  case kind::graphics_pipeline:
    return "graphics_pipeline";
  case kind::compute_pipeline:
    return "compute_pipeline";
  case kind::undefined:
  default:
    return "undefined";
  }
}

/**
 * @brief Resolve a resource kind from its exact canonical name.
 *
 * Matching is case-sensitive and accepts only the lower-case names returned by
 * to_string(). The retired names `pso`, `srb`, and legacy render-core names
 * `binding` and `buffer` are not accepted.
 *
 * @param name Kind name
 * @return Resolved kind, or `std::nullopt` when the name is unknown. The name
 *         `"undefined"` resolves to `kind::undefined`; callers that need a real
 *         resource kind must reject it (the URI parser does).
 */
[[nodiscard]] constexpr std::optional<kind> kind_from_string(std::string_view name) noexcept {
  for (kind value : all_kinds) {
    if (name == to_string(value)) {
      return value;
    }
  }
  return std::nullopt;
}

/**
 * @brief Write the canonical kind name to an output stream.
 *
 * Unknown and `undefined` values write `"undefined"`.
 *
 * @param stream Destination stream
 * @param value Kind to write
 * @return @p stream
 */
inline std::ostream& operator<<(std::ostream& stream, kind value) { return stream << to_string(value); }

} // namespace resource
} // namespace cyberverse
