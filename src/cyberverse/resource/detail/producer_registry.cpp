/**
 * @file producer_registry.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of immutable producer lookup and parameter loading
 * @version 0.5
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/producer_registry.hpp"

#include <algorithm>
#include <exception>
#include <expected>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace cyberverse {
namespace resource {
namespace detail {

producer_registry::producer_registry(producer_map_type producers) : producers_(std::move(producers)) {
  for (const auto& [id, producer] : producers_) {
    if (id.empty()) {
      throw std::invalid_argument("producer_registry: producer id is empty");
    }
    if (!producer) {
      throw std::invalid_argument("producer_registry: producer implementation is null");
    }
  }
}

bool producer_registry::contains(std::string_view id) const noexcept { return find(id) != nullptr; }

producer_base* producer_registry::find(std::string_view id) const noexcept {
  const auto entry = std::find_if(producers_.begin(), producers_.end(), [id](const auto& pair) {
    return std::string_view{ pair.first } == id;
  });
  return entry == producers_.end() ? nullptr : entry->second.get();
}

bool producer_registry::validate(const desc::producer& descriptor) const noexcept { return contains(descriptor.id); }

std::expected<producer_registry::producer_params_type, std::error_code>
producer_registry::decode(const producer_base& producer, std::uint32_t version, const producer_params_type& params) {
  try {
    auto decoded = producer.load_params(version, params);
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    return producer_params_type{ std::move(*decoded) };
  } catch (const std::exception&) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  } catch (...) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
}

std::expected<producer_registry::producer_params_type, std::error_code>
producer_registry::bind_params(const producer_base& producer, const desc::producer& declaration) const {
  const producer_params_type params = declaration.params.value_or(producer_params_type{});
  if (params.state() != producer_params_type::value_state::source) {
    return params;
  }
  return decode(producer, declaration.version, params);
}

std::expected<producer_registry::producer_params_type, std::error_code>
producer_registry::load_params(std::string_view id, std::uint32_t version, const producer_params_type& params) const {
  const producer_base* producer = find(id);
  if (producer == nullptr) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  if (params.state() != producer_params_type::value_state::source) {
    return params;
  }
  return decode(*producer, version, params);
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
