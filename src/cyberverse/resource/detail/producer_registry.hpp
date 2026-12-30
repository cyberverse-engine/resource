/**
 * @file producer_registry.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Immutable producer lookup and parameter decoding
 * @version 0.6
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>

#include "cyberverse/resource/desc/recipe.hpp"
#include "cyberverse/resource/producer_base.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/**
 * @brief Immutable lookup table from producer id to implementation.
 *
 * The registry is populated once during initialization and never mutated
 * afterwards. It owns each producer through `unique_ptr<producer_base>` and is
 * move-only; concurrent reads after publication are safe as long as producer
 * implementations are themselves thread-safe for const calls.
 *
 * The version is not part of the map key: one producer implementation receives
 * the recipe's requested version in `validate`/`execute`/`load_params` and
 * decides which versions it supports.
 *
 * The constructor, lookup, validation, and parameter binding methods are
 * implemented; there is no registration or mutation API after construction.
 */
class producer_registry {
public:
  /** @brief Owned producer id -> implementation map. */
  using producer_map_type = std::unordered_map<std::string, std::unique_ptr<producer_base>>;

  /** @brief Type-erased producer parameters returned by parameter binding. */
  using producer_params_type = desc::producer_params;

  producer_registry() = delete;

  /**
   * @brief Build the registry from @p producers.
   *
   * @param producers Complete producer map; keys are non-empty ids
   *
   * @throw std::invalid_argument When a key is empty or an implementation is null
   * @throw std::bad_alloc When storing the map fails
   */
  explicit producer_registry(producer_map_type producers);

  producer_registry(const producer_registry&) = delete;
  producer_registry(producer_registry&&) noexcept = default;
  producer_registry& operator=(const producer_registry&) = delete;
  producer_registry& operator=(producer_registry&&) noexcept = default;
  ~producer_registry() = default;

  /**
   * @brief Whether @p id names a registered producer.
   *
   * @param id Producer identifier
   * @return True when the exact id is registered
   */
  [[nodiscard]] bool contains(std::string_view id) const noexcept { return find(id) != nullptr; }

  /**
   * @brief Find the producer registered for @p id.
   *
   * @param id Producer identifier
   * @return Producer pointer, or null when @p id is not registered
   */
  [[nodiscard]] producer_base* find(std::string_view id) const noexcept {
    const auto entry = std::find_if(producers_.begin(), producers_.end(), [id](const auto& pair) {
      return std::string_view{ pair.first } == id;
    });
    return entry == producers_.end() ? nullptr : entry->second.get();
  }

  /**
   * @brief Whether @p producer's id is registered.
   *
   * Only the id is checked here. Version, parameters, and input declarations
   * are validated by the producer's own `validate()` during admission.
   *
   * @param descriptor Recipe producer descriptor
   * @return True when the producer id is registered
   */
  [[nodiscard]] bool validate(const desc::producer& descriptor) const noexcept { return contains(descriptor.id); }

  /**
   * @brief Resolve @p id and decode source parameters through its producer.
   *
   * Convenience entry point for callers that only have an id. The production
   * definition-conversion path resolves the producer first and calls
   * `bind_params()` so the lookup happens once. A producer that returns an
   * empty pointer yields an empty `params_type`; a returned error code is
   * forwarded unchanged. Empty and decoded values are returned as-is without
   * calling the producer.
   *
   * @param id Producer identifier
   * @param version Producer implementation version
   * @param params Parameter value; decoded/empty pass through
   * @return Erased decoded parameters, or an error for unknown
   *         producer/invalid params
   *
   * @note The core library does not parse source formats and does not depend on
   *       Boost; typed decoding is provided by `params_decoder<T>`.
   */
  [[nodiscard]] std::expected<producer_params_type, std::error_code>
  load_params(std::string_view id, std::uint32_t version, const producer_params_type& params) const;

  /**
   * @brief Bind a possibly source declaration through @p producer.
   *
   * The producer must already be resolved by the caller; this function does
   * not look it up again. A nullopt, decoded, or empty declaration is returned
   * as a copy without calling the producer. A source declaration is forwarded to
   * `producer.load_params(version, params)`: its `error_code` is passed through
   * unchanged, a successful null value becomes empty parameters, and an
   * exception is converted to `std::errc::invalid_argument`.
   *
   * @param producer Resolved producer implementation; must outlive the call
   * @param declaration Producer descriptor whose params may be source
   * @return Decoded parameters, or the producer's first decoding error
   *
   * @note This is the single producer-parameter decoding boundary used by
   *       `manager::make_recipe_definition()`.
   */
  [[nodiscard]] std::expected<producer_params_type, std::error_code>
  bind_params(const producer_base& producer, const desc::producer& declaration) const;

private:
  /**
   * @brief Forward source parameters to @p producer and normalize its result.
   *
   * @param producer Resolved producer implementation
   * @param version Producer implementation version
   * @param params Parameters in the source state
   * @return Decoded parameters, or the producer's decoding error; an exception
   *         thrown by the producer becomes `std::errc::invalid_argument`
   */
  [[nodiscard]] static std::expected<producer_params_type, std::error_code>
  decode(const producer_base& producer, std::uint32_t version, const producer_params_type& params);

  /** @brief Owned immutable producer map. */
  producer_map_type producers_;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
