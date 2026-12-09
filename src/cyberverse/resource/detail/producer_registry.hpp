/**
 * @file producer_registry.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Immutable producer lookup and parameter decoding
 * @version 0.2
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>

#include "cyberverse/resource/producer_base.hpp"
#include "cyberverse/resource/recipe_desc.hpp"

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
 * The constructor, lookup, validation, and JSON parameter forwarding methods
 * are implemented; there is no registration or mutation API after construction.
 */
class producer_registry {
public:
  /** @brief Owned producer id -> implementation map. */
  using producer_map_type = std::unordered_map<std::string, std::unique_ptr<producer_base>>;

  /** @brief Type-erased producer parameters returned by load_params(). */
  using producer_params_type = recipe_desc::producer_type::params_type;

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
  [[nodiscard]] bool contains(std::string_view id) const noexcept;

  /**
   * @brief Find the producer registered for @p id.
   *
   * @param id Producer identifier
   * @return Producer pointer, or null when @p id is not registered
   */
  [[nodiscard]] producer_base* find(std::string_view id) const noexcept;

  /**
   * @brief Whether @p producer's id is registered.
   *
   * Only the id is checked here. Version, parameters, and input declarations
   * are validated by the producer's own `validate()` during admission.
   *
   * @param producer Recipe producer descriptor
   * @return True when the producer id is registered
   */
  [[nodiscard]] bool validate(const recipe_desc::producer_type& producer) const noexcept;

  /**
   * @brief Decode JSON parameters through the registered producer.
   *
   * Finds the producer by @p id and forwards to its `load_params()` hook. A
   * producer that returns an empty pointer yields an empty `params_type`.
   *
   * @param id Producer identifier
   * @param version Producer implementation version
   * @param json_text JSON parameter text
   * @return Erased parameters, or an error for unknown producer/invalid params
   *
   * @note The core library does not parse JSON and does not depend on Boost.
   */
  [[nodiscard]] std::expected<producer_params_type, std::error_code>
  load_params(std::string_view id, std::uint32_t version, std::string_view json_text) const;

private:
  /** @brief Owned immutable producer map. */
  producer_map_type producers_;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
