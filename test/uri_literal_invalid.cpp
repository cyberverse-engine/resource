/**
 * @file uri_literal_invalid.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Negative compile test: uppercase org must be rejected by the literal
 * @version 0.1
 * @date 2026-12-05
 *
 * @copyright Copyright (c) 2026
 *
 * @note This file is intentionally ill-formed. CTest compiles it with
 *       -fsyntax-only and expects failure; it is never added to a target.
 *
 */
#include "cyberverse/resource/uri.hpp"

using namespace cyberverse::resource;
using namespace cyberverse::resource::literals;

constexpr auto invalid_org = "@texture/Org/path"_uri;
