/**
 * @file producer_base.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Public producer interface for stdexec-driven recipe evaluation
 * @version 0.1
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

#include <stdexec/execution.hpp>

#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/kind.hpp"
#include "cyberverse/resource/recipe_desc.hpp"

namespace cyberverse {
namespace resource {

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
  using params_type = recipe_desc::producer_type::params_type;

  /** @brief One declared input: producer port name and dependency kind. */
  using input_declaration_type = std::tuple<std::string, resource::kind>;

  /** @brief One materialized input: producer port name and asset value. */
  using input_data_type = std::tuple<std::string, std::shared_ptr<asset_data>>;

  /** @brief Asynchronous result of one producer invocation. */
  using task_type = stdexec::task<std::shared_ptr<asset_data>>;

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
   * @return Sender completing with the produced asset data
   *
   * @note Input names are unique and match the declarations passed to
   *       validate(). The span itself is borrowed; copy tuples if the task needs
   *       them after suspension. Returning null is a producer contract failure.
   * @note Exceptions propagate through the task's exception_ptr completion.
   */
  [[nodiscard]] virtual task_type
  execute(std::uint32_t version, const params_type& params, std::span<input_data_type> inputs) const = 0;

  /**
   * @brief Decode JSON parameters into a type-erased value.
   *
   * The caller supplies canonical/self-contained JSON text. The producer owns
   * the concrete parameter type and returns a shared immutable erased value.
   * A null result means the producer has no parameters. Invalid JSON or an
   * unsupported version must throw; the registry converts that to an error.
   *
   * @param version Producer implementation version
   * @param json_text JSON parameter text; empty when there are no parameters
   * @return Immutable erased parameters, or null for no parameters
   *
   * @note This interface deliberately has no Boost dependency. A future
   *       recipe_json adapter converts boost::json::value to text and forwards
   *       to this hook.
   */
  [[nodiscard]] virtual std::shared_ptr<const void> load_params(std::uint32_t version,
                                                                std::string_view json_text) const = 0;
};

} // namespace resource
} // namespace cyberverse
