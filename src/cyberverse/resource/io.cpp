/**
 * @file io.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Stream insertion operators for kind and uri
 * @version 0.1
 * @date 2026-12-05
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/kind.hpp"
#include "cyberverse/resource/uri.hpp"

#include <ostream>

namespace cyberverse {
namespace resource {

std::ostream& operator<<(std::ostream& stream, kind value) { return stream << to_string(value); }

std::ostream& operator<<(std::ostream& stream, uri value) { return stream << value.text(); }

} // namespace resource
} // namespace cyberverse
