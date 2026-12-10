/**
 * @file recipe_definition.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of the immutable recipe definition
 * @version 0.4
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/recipe_definition.hpp"

#include <algorithm>
#include <cassert>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cyberverse {
namespace resource {
namespace detail {

recipe_definition::recipe_definition(resource::uri target,
                                     resource::kind kind,
                                     desc::recipe_role role,
                                     std::vector<dependency_type> dependencies,
                                     producer_base* producer,
                                     desc::producer producer_desc)
    : target_(target)
    , kind_(kind)
    , role_(role)
    , dependencies_(std::move(dependencies))
    , producer_(producer)
    , producer_desc_(std::move(producer_desc)) {
  assert(target_.is_valid());
  if (producer_ == nullptr) {
    throw std::invalid_argument("recipe_definition: producer is null");
  }
  if (producer_desc_.params && producer_desc_.params->state() == desc::producer_params::value_state::source) {
    throw std::invalid_argument("recipe_definition: producer params are still in source form");
  }
  if (!is_valid(kind_) || kind_ != target_.kind()) {
    throw std::invalid_argument("recipe_definition: kind does not match the target URI");
  }

  std::unordered_set<std::string> names;
  std::unordered_set<resource::uri> uris;
  names.reserve(dependencies_.size());
  uris.reserve(dependencies_.size());
  for (const dependency_type& dependency : dependencies_) {
    assert(dependency.uri.is_valid());
    assert(dependency.uri != target_);
    if (dependency.name.empty()) {
      throw std::invalid_argument("recipe_definition: dependency name is empty");
    }
    if (!names.insert(dependency.name).second) {
      throw std::invalid_argument("recipe_definition: duplicate dependency name");
    }
    if (!uris.insert(dependency.uri).second) {
      throw std::invalid_argument("recipe_definition: duplicate dependency URI");
    }
  }

  std::sort(dependencies_.begin(), dependencies_.end(), [](const dependency_type& lhs, const dependency_type& rhs) {
    return lhs.uri.text() < rhs.uri.text();
  });
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
