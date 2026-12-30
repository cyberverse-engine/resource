/**
 * @file producer_base.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Public producer interface for stdexec-driven recipe evaluation
 * @version 0.4
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <tuple>

#include <stdexec/execution.hpp>

#include "cyberverse/resource/desc/recipe.hpp"
#include "cyberverse/resource/kind.hpp"
#include "cyberverse/resource/shared_owner.hpp"

namespace cyberverse {
namespace resource {

/**
 * @brief One materialized dependency passed to a producer.
 *
 * `name` is the producer input port, `kind` is the dependency URI's catalog
 * kind from the recipe definition, and `value` is the concrete type-erased
 * content version (a shared_owner). Producers perform typed access through
 * `value->cast<T>()`; they do not receive manager publication records.
 */
struct producer_input {
  /** @brief Producer input port name. */
  std::string name;

  /** @brief Recipe dependency catalog kind. */
  resource::kind kind = resource::kind::undefined;

  /** @brief Concrete type-erased content version. */
  std::shared_ptr<const shared_owner> value;
};

/**
 * @brief Public base class for one producer implementation.
 *
 * A producer is intentionally URI-agnostic: it receives named dependency
 * values, not URIs, and its output kind is part of its implementation contract.
 * Producers are stored behind this virtual interface so the registry can map a
 * stable producer id to an arbitrary implementation without RTTI. This type is
 * public because other libraries derive their producer implementations from it.
 *
 * Thread safety: `validate`, `execute`, and `load_params` are const and may be
 * called concurrently after construction. Implementations must keep their own
 * state immutable or synchronize it.
 */
class producer_base {
public:
  /** @brief Type-erased producer parameters. */
  using params_type = desc::producer_params;

  /** @brief One declared input: producer port name and dependency kind. */
  using input_declaration_type = std::tuple<std::string, resource::kind>;

  /** @brief One materialized input: port name, recipe kind, and owner. */
  using input_data_type = producer_input;

  /**
   * @brief Asynchronous result of one producer invocation.
   *
   * The recipe node's URI/definition supplies the output kind separately.
   * Producers return only a concrete owner; no asset record wraps it.
   */
  using task_type = stdexec::task<std::shared_ptr<const shared_owner>>;

  virtual ~producer_base() = default;

  /**
   * @brief Validate version, parameters, and input declarations.
   *
   * Called during load admission before any dependency data is materialized.
   * The producer must check that @p version is supported, that @p params match
   * that version's contract, and that the named/kinded inputs match what it
   * expects. Names in @p inputs are unique.
   *
   * @param version Producer implementation version from the recipe
   * @param params Type-erased parameters; empty when the producer has none
   * @param inputs Non-owning declaration span, valid only during this call
   * @return True when the invocation is valid; false rejects the load plan
   *
   * @note The producer must not retain @p inputs or @p params references beyond
   *       this call. Returning false or throwing rejects the whole load plan.
   */
  [[nodiscard]] virtual bool
  validate(std::uint32_t version, const params_type& params, std::span<input_declaration_type> inputs) const = 0;

  /**
   * @brief Build the output value asynchronously.
   *
   * The returned task is a stdexec sender. Implementations must not block the
   * calling thread; they may co_await other senders inside the task. Cancellation
   * is inherited from the task environment's stop token.
   *
   * @param version Producer implementation version
   * @param params Type-erased parameters matched by the caller's prior validate()
   * @param inputs Non-owning named input values; valid until the returned task
   *        completes
   * @return Sender completing with the produced concrete shared owner
   *
   * @note Input names are unique and match the declarations passed to
   *       validate(). The span itself is borrowed; copy tuples if the task needs
   *       them after suspension. Returning null is a producer contract failure.
   * @note Exceptions propagate through the task's exception_ptr completion.
   */
  [[nodiscard]] virtual task_type
  execute(std::uint32_t version, const params_type& params, std::span<input_data_type> inputs) const = 0;

  /**
   * @brief Decode source parameters into a type-erased decoded value.
   *
   * Called by `detail::producer_registry::bind_params()` while converting a
   * source `desc::recipe` into a `detail::recipe_definition`. Wire-format
   * adapters never call this hook directly; they only store the source
   * fragment and its format in the descriptor and leave producer resolution to
   * the manager.
   *
   * The producer owns the concrete parameter type and returns a shared
   * immutable erased value. A successful null result means the producer has no
   * parameters. Expected failures (unsupported format, parse error, version or
   * schema mismatch) must be returned as `std::unexpected(error_code)`; the
   * code is forwarded unchanged to the loading handle. Throwing from this hook
   * is an implementation defect: the registry converts it to
   * `std::errc::invalid_argument`.
   *
   * @param version Producer implementation version
   * @param params Source parameters; `state() == value_state::source`
   * @return Decoded immutable parameters, or the first decoding error
   *
   * @note The state is `source` whenever this hook is called; empty and decoded
   *       values are passed through by the registry without invoking the
   *       producer. Typed decoding is provided by `params_decoder<T>` in the
   *       optional `desc/format_decoder.hpp` header; this interface deliberately
   *       has no Boost or wire-format dependency.
   */
  [[nodiscard]] virtual std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t version, const params_type& params) const = 0;
};

} // namespace resource
} // namespace cyberverse
