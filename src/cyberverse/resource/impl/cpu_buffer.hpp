/**
 * @file cpu_buffer.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Immutable CPU byte buffer resource value.
 * @version 0.1
 * @date 2026-12-23
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace cyberverse::resource {

/**
 * @brief Immutable CPU-side byte snapshot published as kind::cpu_buffer.
 *
 * This is generic resource data, independent of any renderer. GPU properties
 * such as buffer mode, stride, and usage are declared by a consumer's GPU
 * upload producer, not by this CPU value.
 */
struct cpu_buffer {
  /** @brief Shared immutable bytes; byte_size() is bytes->size(). */
  std::shared_ptr<const std::vector<std::byte>> bytes;

  [[nodiscard]] bool valid() const noexcept { return bytes != nullptr && !bytes->empty(); }

  /** @brief Read-only byte range of the snapshot. */
  [[nodiscard]] std::span<const std::byte> data() const noexcept {
    return bytes != nullptr ? std::span<const std::byte>{ *bytes } : std::span<const std::byte>{};
  }

  /** @brief Number of source bytes. */
  [[nodiscard]] std::uint64_t byte_size() const noexcept {
    return bytes != nullptr ? static_cast<std::uint64_t>(bytes->size()) : 0;
  }
};

/** @brief Copy @p bytes into a new immutable cpu_buffer snapshot. */
[[nodiscard]] inline cpu_buffer make_cpu_buffer(std::span<const std::byte> bytes) {
  cpu_buffer result;
  result.bytes = std::make_shared<const std::vector<std::byte>>(bytes.begin(), bytes.end());
  return result;
}

} // namespace cyberverse::resource
