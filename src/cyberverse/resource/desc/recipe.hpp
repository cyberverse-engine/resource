/**
 * @file recipe.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Recipe description data model
 * @version 0.7
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <concepts>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include "cyberverse/resource/desc/format.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

template <class T, class Derived>
class params_decoder_base;

namespace detail {

struct producer_params_access;

} // namespace detail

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
 * @brief One recipe dependency.
 *
 * The dependency name is the key of `recipe::dependencies`, so it is not stored
 * twice. Names are exact, case-sensitive, and must be non-empty; URI text and
 * uniqueness are validated while converting a `recipe` into a
 * `detail::recipe_definition`.
 */
struct recipe_dependency {
  /** @brief Exact URI text of the dependency recipe */
  std::string uri;
};

/**
 * @brief Producer parameters in decoded or source form.
 *
 * A value is in one of three states:
 * - empty: the producer has no parameters;
 * - decoded: an immutable, process-local value of the concrete type owned by
 *   the producer selected by the enclosing producer `id`/`version`;
 * - source: an unparsed, self-contained source fragment plus the wire format
 *   that produced it.
 *
 * Source values are a staging representation only. The producer registry binds
 * them through the selected producer's `load_params()` before a
 * `detail::recipe_definition` is constructed; definitions never store a source
 * value. The source format and text are private: format adapters create them
 * with `from_source()` and typed decoding goes through `params_decoder<T>` in
 * the optional `desc/format_decoder.hpp` header. The concrete decoded type is
 * known only to the producer selected by the enclosing `id`/`version`. There is
 * no RTTI-based type check: a producer must validate the type/version contract
 * before calling `as<T>()`.
 */
class producer_params {
public:
  /**
   * @brief State of a params value.
   */
  enum class value_state : std::uint8_t {
    /** @brief No parameters */
    empty = 0,
    /** @brief Immutable decoded value of the producer's parameter type */
    decoded,
    /** @brief Unparsed source fragment plus its wire format */
    source,
  };

  /** @brief Create empty parameters. */
  producer_params() noexcept = default;

  /**
   * @brief Adopt already type-erased decoded parameters.
   *
   * @param value Immutable erased value; may be null for no parameters
   */
  explicit producer_params(std::shared_ptr<const void> value) noexcept
      : value_(std::move(value)), state_(value_ ? value_state::decoded : value_state::empty) {}

  /**
   * @brief Store a decoded copy of @p value.
   *
   * @tparam T Concrete parameter type; must not be `producer_params`
   * @param value Parameter value to store
   *
   * @throw std::bad_alloc When allocating the shared value fails
   */
  template <class T>
    requires(!std::same_as<std::remove_cvref_t<T>, producer_params>)
  explicit producer_params(T value)
      : value_(std::make_shared<std::remove_cvref_t<T>>(std::move(value))), state_(value_state::decoded) {}

  /**
   * @brief Create parameters from a source fragment in @p format.
   *
   * This is the wire/import entry point. The text is stored verbatim and is
   * not parsed or validated here; typing is performed by `params_decoder<T>`
   * during `recipe` -> `detail::recipe_definition` conversion. An empty text
   * produces empty parameters.
   *
   * @param format Wire format of @p text
   * @param text Self-contained parameter source; ownership is transferred
   * @return Source parameters, or empty parameters for empty text
   *
   * @throw std::bad_alloc When storing the text fails
   */
  [[nodiscard]] static producer_params from_source(recipe_format format, std::string text);

  producer_params(const producer_params&) = default;
  producer_params& operator=(const producer_params&) = default;

  /**
   * @brief Move parameters, leaving @p other empty.
   *
   * @param other Parameters to move from
   */
  producer_params(producer_params&& other) noexcept
      : format_(other.format_)
      , text_(std::move(other.text_))
      , value_(std::move(other.value_))
      , state_(std::exchange(other.state_, value_state::empty)) {}

  /**
   * @brief Move-assign parameters, leaving @p other empty.
   *
   * @param other Parameters to move from
   * @return This value
   */
  producer_params& operator=(producer_params&& other) noexcept {
    if (this != &other) {
      format_ = other.format_;
      text_ = std::move(other.text_);
      value_ = std::move(other.value_);
      state_ = std::exchange(other.state_, value_state::empty);
    }
    return *this;
  }
  ~producer_params() = default;

  /**
   * @brief Whether this value holds no parameters.
   *
   * @return True when empty
   */
  [[nodiscard]] bool empty() const noexcept { return state_ == value_state::empty; }

  /**
   * @brief Current params state.
   *
   * @return Empty, decoded, or source
   */
  [[nodiscard]] value_state state() const noexcept { return state_; }

  /**
   * @brief Raw decoded erased pointer.
   *
   * @return Pointer to the immutable decoded value, or null when this value is
   *         empty or source
   */
  [[nodiscard]] const void* get() const noexcept { return state_ == value_state::decoded ? value_.get() : nullptr; }

  /**
   * @brief View the decoded value as @p T.
   *
   * This is an unchecked, producer-internal view. The caller must have
   * validated the producer version/parameter contract first; a mismatched `T`
   * is undefined behavior. There is deliberately no RTTI type check. Source
   * values return null instead of exposing the source fragment through @p T.
   *
   * @tparam T Concrete parameter type expected by the producer
   * @return Pointer to the decoded value, or null when not decoded
   */
  template <class T>
  [[nodiscard]] const std::remove_cvref_t<T>* as() const noexcept {
    return state_ == value_state::decoded ? static_cast<const std::remove_cvref_t<T>*>(value_.get()) : nullptr;
  }

private:
  template <class T, class Derived>
  friend class params_decoder_base;
  friend struct detail::producer_params_access;

  /** @brief Wire format of @c text_ while in the source state. */
  recipe_format format_ = recipe_format::json;

  /** @brief Unparsed source fragment while in the source state. */
  std::shared_ptr<const std::string> text_;

  /** @brief Immutable decoded value while in the decoded state. */
  std::shared_ptr<const void> value_;

  /** @brief Current params state. */
  value_state state_ = value_state::empty;
};

/**
 * @brief Producer identity and the parameters to decode.
 */
struct producer {
  /** @brief Stable producer/loader identifier, for example `"texture.decode"` */
  std::string id;

  /** @brief Producer implementation version; required for a wire description */
  std::uint32_t version{};

  /**
   * @brief Producer parameters, or nullopt when the producer has none.
   *
   * A wire description may omit the field; the manager normalizes nullopt to
   * empty `producer_params` before converting the recipe into a definition.
   */
  std::optional<producer_params> params;
};

/**
 * @brief Description of one recipe and its producer.
 *
 * `recipe` is the public description of one recipe: the exact URI text, its
 * visibility role, optional named dependency texts, and the producer that
 * builds the value. It is a plain aggregate with public fields and no
 * validation. The output kind is derived from `uri` during definition
 * conversion; it is not stored separately.
 *
 * `uri`, `role`, and `producer` are required in a wire description. The import
 * layer resolves and validates their contents; `dependencies` and producer
 * `params` may be absent (`nullopt`).
 *
 * Producer parameters are either decoded process-local values (programmatic
 * construction) or a source fragment plus its wire format (string/stream/file
 * import). Source values are a staging form: the producer registry binds them
 * through the selected producer's `load_params()` while the manager converts a
 * description into a `detail::recipe_definition`. A format adapter can
 * therefore parse and store the parameter source without resolving producers;
 * it must not decode through the registry itself. Typed decoding is performed
 * by `params_decoder<T>` in the optional `desc/format_decoder.hpp` header. An
 * empty params value means the producer has no parameters.
 */
struct recipe {
  /** @brief Exact URI text of the asset this recipe builds */
  std::string uri;

  /** @brief Visibility role of the recipe; required for a wire description */
  recipe_role role{};

  /**
   * @brief Named recipe dependencies, or nullopt when none are declared.
   *
   * The map key is the producer input port. Decoding may collapse duplicate
   * wire keys; empty names, exact URI validity, duplicates, and self-dependencies
   * are validated while converting the description into a
   * `detail::recipe_definition`. URI handles and ordering are internal to the
   * definition. A nullopt value is treated as an empty dependency set.
   */
  std::optional<std::unordered_map<std::string, recipe_dependency>> dependencies;

  /** @brief Producer that builds the value from the named dependency values */
  desc::producer producer;
};

} // namespace desc
} // namespace resource
} // namespace cyberverse
