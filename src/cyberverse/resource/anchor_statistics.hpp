/**
 * @file anchor_statistics.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Resource availability counts for one anchor scope.
 * @version 0.1
 * @date 2026-12-30
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>

namespace cyberverse::resource {

/**
 * @brief Resource availability counts for one anchor scope.
 *
 * The counts describe resource facts only. They do not distinguish loading,
 * waiting, or failure; those outcomes belong to the `load_handle_type`
 * returned by an explicit load request.
 */
struct anchor_statistics {
  /** @brief Number of distinct supported anchors in the scope. */
  std::size_t total = 0;

  /** @brief Number of those anchors with a current resource version. */
  std::size_t ready = 0;

  /** @brief Number of those anchors without a current resource version. */
  std::size_t missing = 0;
};

} // namespace cyberverse::resource
