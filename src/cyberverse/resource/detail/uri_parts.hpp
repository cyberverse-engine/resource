/**
 * @file uri_parts.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Immutable registered URI payload shared by the handle and registry.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <string>

#include "cyberverse/resource/kind.hpp"
#include "cyberverse/resource/types.hpp"

namespace cyberverse::resource::detail {

/**
 * @brief Immutable registered URI payload owned by the hidden registry.
 *
 * The registry stores these in a stable per-shard deque, so uri can keep a raw
 * pointer and never needs to look the object up again by uno.
 */
struct uri_parts {
  resource::kind kind;
  std::string text;
  std::string org;
  std::string path;
  uno id = no_uno;
};

} // namespace cyberverse::resource::detail
