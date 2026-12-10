/**
 * @file format.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Supported recipe description/source wire formats
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <string_view>

namespace cyberverse {
namespace resource {
namespace desc {

/**
 * @brief Wire format of a recipe description source.
 *
 * The enumerators describe the source syntax of a `recipe` document (and of
 * the producer-parameter subtree carried by it). They are append-only: never
 * renumber or reuse a value.
 *
 * A format is a property of the wire source, not of the decoded producer
 * parameters. `producer_params` stores the source text and this format tag;
 * typed decoding is performed by `params_decoder<T>` in the optional
 * `desc/format_decoder.hpp` header.
 */
enum class recipe_format : std::uint8_t {
  /** @brief JSON document */
  json = 0,
  /** @brief YAML document (reserved; no adapter yet) */
  yaml,
  /** @brief XML document (reserved; no adapter yet) */
  xml,
};

/**
 * @brief Canonical diagnostic name of @p value.
 *
 * @param value Recipe format
 * @return `"json"`, `"yaml"`, or `"xml"`
 */
[[nodiscard]] constexpr std::string_view to_string(recipe_format value) noexcept {
  switch (value) {
  case recipe_format::json:
    return "json";
  case recipe_format::yaml:
    return "yaml";
  case recipe_format::xml:
    return "xml";
  }
  return "json";
}

} // namespace desc
} // namespace resource
} // namespace cyberverse
