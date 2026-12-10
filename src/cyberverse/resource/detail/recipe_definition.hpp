/**
 * @file recipe_definition.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Immutable, parsed content of one recipe
 * @version 0.6
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <span>
#include <string>
#include <vector>

#include "cyberverse/resource/desc/recipe.hpp"
#include "cyberverse/resource/kind.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {

class producer_base;

namespace detail {

/**
 * @brief Immutable, parsed content of one recipe.
 *
 * A definition is the graph's internal representation of a single recipe,
 * after URI parsing and dependency normalization. It is deliberately distinct
 * from the expression-level `desc::recipe`:
 * - it stores `resource::uri` handles instead of URI text;
 * - it stores an explicit output `resource::kind`;
 * - its dependencies carry a producer input name and are sorted by exact URI
 *   text;
 * - it never owns a source, priority, cache weight, recipe hash, or
 *   fingerprint.
 *
 * A definition stores both the resolved, non-owning `producer_base*` selected
 * by the import layer and the original producer descriptor (id/version/params).
 * The descriptor supplies the invocation contract; the pointer supplies the
 * implementation. The producer owner must outlive every definition and every
 * graph/load plan that holds it. The descriptor's parameters are always in
 * decoded form: a source `desc::recipe` must be bound through the producer
 * before a definition is constructed.
 *
 * Definitions are immutable value types and are shared through
 * `std::shared_ptr<const recipe_definition>` by recipe nodes and load plans.
 * They are not synchronized; because no mutator is exposed, concurrent reads
 * are safe.
 */
class recipe_definition {
public:
  /**
   * @brief One named, parsed recipe dependency.
   *
   * The name is the producer input port. Names are exact, case-sensitive,
   * non-empty, and unique within one definition. The URI is the resolved
   * dependency identity.
   */
  struct dependency_type {
    /** @brief Producer input name */
    std::string name;

    /** @brief Resolved dependency URI */
    resource::uri uri;
  };

  /**
   * @brief Create a definition and normalize its named dependency list.
   *
   * Dependencies are validated, sorted by exact URI text, and stored without
   * duplicates. Names must be non-empty and unique; dependency URIs must also
   * be unique in this stage.
   *
   * @param target URI whose asset this recipe builds; must be valid
   * @param kind Output resource kind; must equal `target.kind()`
   * @param role Visibility role of the recipe
   * @param dependencies Named recipe dependencies
   * @param producer Resolved, non-owning producer implementation; must be non-null
   * @param producer_desc Producer descriptor with id/version/params; params may
   *        be nullopt or must already be decoded
   *
   * @pre @p target and every dependency URI are valid
   * @pre No dependency equals @p target
   * @pre `!producer_desc.params || producer_desc.params->state() != value_state::source`
   *
   * @throw std::invalid_argument When @p kind is invalid/mismatched, a name is
   *        empty or duplicated, a dependency URI is duplicated, @p producer is
   *        null, or the producer parameters are still in source form
   * @throw std::bad_alloc When allocating the normalized dependency list fails
   */
  recipe_definition(resource::uri target,
                    resource::kind kind,
                    desc::recipe_role role,
                    std::vector<dependency_type> dependencies,
                    producer_base* producer,
                    desc::producer producer_desc);

  recipe_definition(const recipe_definition&) = default;
  recipe_definition(recipe_definition&&) noexcept = default;
  recipe_definition& operator=(const recipe_definition&) = default;
  recipe_definition& operator=(recipe_definition&&) noexcept = default;
  ~recipe_definition() = default;

  /**
   * @brief URI whose asset this recipe builds.
   *
   * @return Registered URI identity
   */
  [[nodiscard]] resource::uri uri() const noexcept { return target_; }

  /**
   * @brief Resource kind this recipe produces.
   *
   * @return Output kind; always valid and equal to `uri().kind()`
   */
  [[nodiscard]] resource::kind kind() const noexcept { return kind_; }

  /**
   * @brief Visibility role of the recipe.
   *
   * @return Recipe role
   */
  [[nodiscard]] desc::recipe_role role() const noexcept { return role_; }

  /**
   * @brief Named dependencies in exact URI-text order, without duplicates.
   *
   * Read-only view into the definition's own storage; it stays valid for the
   * definition's lifetime. The order is also the producer input order.
   *
   * @return Normalized named dependency list
   */
  [[nodiscard]] std::span<const dependency_type> dependencies() const noexcept { return dependencies_; }

  /**
   * @brief Resolved producer implementation that builds the value.
   *
   * The pointer is non-owning. The producer owner must outlive this definition
   * and every graph/load plan that holds a copy.
   *
   * @return Producer implementation; never null for a successfully constructed
   *         definition
   */
  [[nodiscard]] producer_base* producer() const noexcept { return producer_; }

  /**
   * @brief Producer descriptor carried from the parsed recipe description.
   *
   * The descriptor's parameters are always decoded; source text is
   * rejected by the constructor.
   *
   * @return Producer identity and decoded parameters
   */
  [[nodiscard]] const desc::producer& producer_desc() const noexcept { return producer_desc_; }

private:
  /** @brief URI whose asset this recipe builds. */
  resource::uri target_;

  /** @brief Output resource kind. */
  resource::kind kind_;

  /** @brief Visibility role. */
  desc::recipe_role role_;

  /** @brief Named dependencies sorted by URI text. */
  std::vector<dependency_type> dependencies_;

  /** @brief Non-owning resolved producer implementation. */
  producer_base* producer_;

  /** @brief Producer descriptor carried verbatim from the declaration. */
  desc::producer producer_desc_;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
