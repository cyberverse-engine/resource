/**
 * @file described_json.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief JSON tag_invoke support for recipe parameter fragments
 * @version 0.3
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

#include <boost/json.hpp>

#include "cyberverse/resource/desc/format/json/described_recipe.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

namespace detail {

/**
 * @brief Concrete field access used only by the JSON adapter.
 *
 * @c producer_params keeps its wire format and source text private so that
 * callers cannot bypass the state contract. JSON encoding needs to read them
 * when a source description is serialized back to a document.
 */
struct producer_params_access {
  /** @brief Wire format of a source params value. */
  [[nodiscard]] static recipe_format format(const producer_params& params) noexcept { return params.format_; }

  /** @brief Source text, or an empty view when no source text is stored. */
  [[nodiscard]] static std::string_view text(const producer_params& params) noexcept {
    return params.text_ ? std::string_view{ *params.text_ } : std::string_view{};
  }
};

} // namespace detail

/**
 * @brief Decode producer params by preserving the raw JSON fragment.
 *
 * Boost.JSON's described-class support covers recipe, producer, and dependency
 * metadata. `producer_params` is intentionally opaque (it owns private
 * format/text/source state), so it needs this custom conversion. No object or
 * type validation is performed here; the producer's `params_decoder<T>` reports
 * those failures when the description is converted to a definition.
 */
[[nodiscard]] inline producer_params tag_invoke(boost::json::value_to_tag<producer_params>,
                                                const boost::json::value& json) {
  return producer_params::from_source(recipe_format::json, boost::json::serialize(json));
}

/**
 * @brief Encode producer params into JSON.
 *
 * Empty params become an empty object. Source params in JSON are parsed back so
 * the encoded document carries the original tree. Decoded process-local params
 * have no wire representation and cannot be encoded.
 */
inline void tag_invoke(boost::json::value_from_tag, boost::json::value& json, const producer_params& params) {
  switch (params.state()) {
  case producer_params::value_state::empty:
    json = boost::json::object{};
    return;
  case producer_params::value_state::source: {
    if (detail::producer_params_access::format(params) != recipe_format::json) {
      throw std::invalid_argument{ "only JSON producer params can be encoded as JSON" };
    }
    std::error_code error;
    auto parsed = boost::json::parse(detail::producer_params_access::text(params), error);
    if (error) {
      throw std::invalid_argument{ "producer params source is not valid JSON" };
    }
    json = std::move(parsed);
    return;
  }
  case producer_params::value_state::decoded:
  default:
    throw std::invalid_argument{ "decoded producer params cannot be encoded as JSON" };
  }
}

} // namespace desc
} // namespace resource
} // namespace cyberverse
