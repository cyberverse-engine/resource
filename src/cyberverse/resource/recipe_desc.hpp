/**
 * @file recipe_desc.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Recipe creation descriptors
 * @version 0.2
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <concepts>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "cyberverse/resource/kind.hpp"

namespace cyberverse {
namespace resource {

/**
 * @brief Visibility role of a recipe.
 *
 * `intermediate` recipes are only evaluated as dependencies of other recipes;
 * `terminal` recipes are publicly requestable roots. A terminal recipe may still
 * be used as a dependency of another recipe. The enumerators are append-only.
 */
enum class recipe_role : std::uint8_t {
  /** @brief Evaluated only as a dependency of another recipe */
  intermediate = 0,
  /** @brief Publicly requestable recipe root */
  terminal,
};

/**
 * @brief Canonical name of a recipe role.
 *
 * @param value Recipe role
 * @return `"intermediate"` or `"terminal"`
 */
[[nodiscard]] constexpr std::string_view to_string(recipe_role value) noexcept {
  switch (value) {
  case recipe_role::terminal:
    return "terminal";
  case recipe_role::intermediate:
  default:
    return "intermediate";
  }
}

/**
 * @brief Description of one recipe and its producer.
 *
 * `recipe_desc` is the public description of one recipe: the exact URI text,
 * its output kind, its visibility role, named dependency texts, and the
 * producer that builds the value. It remains a plain aggregate with public
 * fields and no validation.
 *
 * All types used only by this descriptor are nested here so they do not add
 * names to `cyberverse::resource`. The descriptor stores text `uri` fields
 * instead of `resource::uri` handles; the future import layer resolves and
 * validates them.
 *
 * The producer parameters are type-erased rather than canonical JSON text.
 * They are process-local and are not generically serializable; a future
 * JSON adapter must use the producer-specific `load_params`/`load_json_params`
 * path to build and encode them. An empty params value means the producer has
 * no parameters.
 */
struct recipe_desc {
  /**
   * @brief One named recipe dependency.
   *
   * The name is the producer input port. Names are exact, case-sensitive, and
   * must be non-empty and unique within one recipe. The URI is the exact text
   * of the dependency recipe.
   */
  struct dependency_type {
    /** @brief Producer input name */
    std::string name;

    /** @brief Exact URI text of the dependency recipe */
    std::string uri;
  };

  /**
   * @brief Producer identity and type-erased parameters.
   *
   * This is a nested plain-data type so the descriptor does not add a
   * namespace-level producer type.
   */
  struct producer_type {
    /**
     * @brief Type-erased, process-local producer parameters.
     *
     * The stored object is immutable once published; copies share the same
     * value. The concrete type is known only to the producer selected by the
     * enclosing `id`/`version`. There is no RTTI-based type check: a producer
     * must validate the type/version contract before calling `as<T>()`.
     *
     * This type is intentionally not serializable. A future JSON adapter
     * builds it from producer-specific `load_params` logic.
     */
    struct params_type {
      /** @brief Create empty parameters. */
      params_type() noexcept = default;

      /**
       * @brief Adopt already type-erased parameters.
       *
       * @param value Immutable erased value; may be null for no parameters
       */
      explicit params_type(std::shared_ptr<const void> value) noexcept : value_(std::move(value)) {}

      /**
       * @brief Store a copy of @p value.
       *
       * @tparam T Concrete parameter type; must not be `params_type`
       * @param value Parameter value to store
       *
       * @throw std::bad_alloc When allocating the shared value fails
       */
      template <class T>
        requires(!std::same_as<std::remove_cvref_t<T>, params_type>)
      explicit params_type(T value) : value_(std::make_shared<std::remove_cvref_t<T>>(std::move(value))) {}

      params_type(const params_type&) = default;
      params_type& operator=(const params_type&) = default;
      params_type(params_type&&) noexcept = default;
      params_type& operator=(params_type&&) noexcept = default;
      ~params_type() = default;

      /**
       * @brief Whether this value holds no parameters.
       *
       * @return True when empty
       */
      [[nodiscard]] bool empty() const noexcept { return !value_; }

      /**
       * @brief Raw erased pointer.
       *
       * @return Pointer to the immutable stored value, or null when empty
       */
      [[nodiscard]] const void* get() const noexcept { return value_.get(); }

      /**
       * @brief View the erased value as @p T.
       *
       * This is an unchecked, producer-internal view. The caller must have
       * validated the producer version/parameter contract first; a mismatched
       * `T` is undefined behavior. There is deliberately no RTTI type check.
       *
       * @tparam T Concrete parameter type expected by the producer
       * @return Pointer to the stored value, or null when empty
       */
      template <class T>
      [[nodiscard]] const std::remove_cvref_t<T>* as() const noexcept {
        return static_cast<const std::remove_cvref_t<T>*>(value_.get());
      }

    private:
      /** @brief Shared immutable erased value. */
      std::shared_ptr<const void> value_;
    };

    /** @brief Stable producer/loader identifier, for example `"texture.decode"` */
    std::string id;

    /** @brief Producer implementation version; the default is the first version */
    std::uint32_t version = 1;

    /** @brief Producer parameters; empty when the producer has none */
    params_type params;
  };

  /** @brief Exact URI text of the asset this recipe builds */
  std::string uri_text;

  /**
   * @brief Resource kind this recipe produces.
   *
   * The import layer must verify that this matches the kind encoded in
   * `uri_text` before creating a `recipe_definition`.
   */
  resource::kind kind = resource::kind::undefined;

  /** @brief Visibility role of the recipe */
  recipe_role role = recipe_role::intermediate;

  /**
   * @brief Named recipe dependencies.
   *
   * Order and duplicates are preserved verbatim; the import layer validates
   * exact URI text, names, and kinds before creating a `recipe_definition`.
   * Names are the producer input ports; URI handles and normalization are
   * internal to `recipe_definition`.
   */
  std::vector<dependency_type> dependencies;

  /** @brief Producer that builds the value from the named dependency values */
  producer_type producer;
};

} // namespace resource
} // namespace cyberverse
