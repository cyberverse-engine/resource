/**
 * @file uri.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Process-wide URI registry and public URI implementation
 * @version 0.1
 * @date 2026-12-05
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/uri.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "cyberverse/resource/detail/uri_syntax.hpp"
#include "cyberverse/resource/error.hpp"

namespace cyberverse {
namespace resource {

namespace detail {

/**
 * @brief Immutable registered URI payload owned by the hidden registry.
 *
 * The registry stores these in a stable per-shard deque, so uri can keep a raw
 * pointer and never needs to look the object up again by uno. The type is
 * defined only in this translation unit; the public header forward-declares it.
 */
struct uri_parts {
  resource::kind kind;
  std::string text;
  std::string org;
  std::string path;
  uno id = no_uno;
};

} // namespace detail

namespace {

/**
 * @brief Number of independently locked URI registry shards.
 *
 * A power of two so the text hash routes to a shard with a mask. Sharding with
 * 32 shards removed most of the former single-lock convoy, but the shared_mutex
 * exclusive-lock path still degrades when concurrent writers collide on a
 * shard. 128 shards spread eight concurrent writers thinly, while limiting the
 * scattered cache footprint that a much larger shard count adds to lookups and
 * full scans of resolved uri parts. Each shard is cache-line aligned so
 * neighboring shards do not false-share their mutex or index state.
 */
constexpr std::size_t k_shard_count = 128;

static_assert((k_shard_count & (k_shard_count - 1)) == 0, "k_shard_count must be a power of two");

/**
 * @brief URI lookup key with a precomputed text hash.
 *
 * make_uri computes the text hash once to choose the shard; storing that hash
 * in the key lets the shard's unordered_map reuse it instead of hashing the
 * text a second time. `text` points into the owning uri_parts, whose deque
 * storage never moves existing elements.
 */
struct registration_key {
  std::string_view text;
  std::size_t hash;
};

/** @brief Hasher that returns the precomputed registration_key hash. */
struct registration_key_hash {
  [[nodiscard]] std::size_t operator()(const registration_key& key) const noexcept { return key.hash; }
};

/** @brief Equality for registration_key: hash first, then exact text. */
struct registration_key_equal {
  [[nodiscard]] bool operator()(const registration_key& lhs, const registration_key& rhs) const noexcept {
    return lhs.hash == rhs.hash && lhs.text == rhs.text;
  }
};

/** @brief Registration index type; the key carries its own precomputed hash. */
using registration_index =
    std::unordered_map<registration_key, detail::uri_parts*, registration_key_hash, registration_key_equal>;

/**
 * @brief One independently locked slice of the URI registry.
 *
 * Each shard owns its stable parts deque and text index; its read-write lock
 * only serializes operations whose text hashes to this shard. The deque is
 * declared before the index so the index, whose keys point into the deque, is
 * destroyed first.
 */
struct alignas(64) uri_registry_shard {
  mutable std::shared_mutex mutex;
  std::deque<detail::uri_parts> parts;
  registration_index index;
};

/**
 * @brief Process-wide URI interning table split into independently locked shards.
 *
 * The registry is intentionally private: consumers only interact through
 * make_uri()/must_make_uri()/uri_literal. A URI text hashes to exactly one
 * shard, so identical text always meets the same lock and index; deduplication
 * and handle identity are unchanged. Reads take that shard's shared lock and
 * insertion takes its exclusive lock. Because the lock is per shard and
 * operations in different shards never share it, registrations and lookups of
 * different URIs proceed in parallel; the only shared write-side state is the
 * one-word uno counter. There is no freeze path.
 */
class uri_registry {
public:
  using registration = detail::uri_parts*;

  /**
   * @brief Number of interned entries, summed across shards.
   *
   * Shards are counted one at a time under their shared locks, so a concurrent
   * registration can make the result a mix of shard observations rather than an
   * instantaneous snapshot. The count never decreases.
   */
  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t total = 0;
    for (const uri_registry_shard& shard : shards_) {
      std::shared_lock lock{ shard.mutex };
      total += shard.parts.size();
    }
    return total;
  }

  /**
   * @brief Find or insert one exact URI text.
   *
   * The text is hashed once and routed to its shard. The already-interned case
   * takes only that shard's shared lock. A miss takes the shard's exclusive lock
   * and rechecks it, which deduplicates concurrent registrations of the same
   * text without involving another shard's lock.
   *
   * Uno values come from one process-wide atomic counter, so they remain the
   * compact id space consumer tables expect; the counter is the only global
   * state the write path touches. A failed insertion after reserving an id
   * consumes it without publishing an entry, so ids may have gaps;
   * uri_registry_size() counts entries, not ids. The registry reports
   * too_many_uris once the counter is exhausted.
   *
   * Storage is appended to the shard's deque before its index entry is
   * inserted. If the index insertion throws, the rollback guard removes the
   * appended payload, so a failed registration never becomes visible. Appended
   * deque elements never move, so the returned parts pointer remains valid for
   * the process lifetime.
   *
   * @param kind Parsed resource kind
   * @param text Exact URI text
   * @param org Parsed organization component
   * @param path Parsed path component
   * @return Stable registered parts, or a registration error
   * @throw std::bad_alloc When allocating the payload or its index entry fails
   */
  [[nodiscard]] std::expected<registration, std::error_code>
  regist(resource::kind kind, std::string_view text, std::string_view org, std::string_view path) {
    const std::size_t hash = std::hash<std::string_view>{}(text);
    const std::size_t shard_index = hash & (k_shard_count - 1);
    uri_registry_shard& shard = shards_[shard_index];
    const registration_key key{ text, hash };

    // Fast path: exact text already registered. No writable state is touched,
    // so the shard's shared lock is enough. The lock is scoped so it is released
    // before the exclusive-lock miss path; shared_mutex has no upgrade.
    {
      std::shared_lock lock{ shard.mutex };
      if (const registration existing = find_in_shard(shard, key); existing != nullptr) {
        return existing;
      }
    }

    std::unique_lock lock{ shard.mutex };

    // Re-check under the exclusive lock: another thread may have won the race.
    if (const registration existing = find_in_shard(shard, key); existing != nullptr) {
      return existing;
    }

    // Reserve one dense process-wide id. The shared counter is what keeps the
    // consumer-table key space compact; a failed insertion later in this block
    // leaves a harmless gap. The counter is 64-bit so it cannot wrap before the
    // 32-bit uno space is exhausted; rejected reservations never wrap.
    const std::uint64_t reserved = next_uno_.fetch_add(1, std::memory_order_relaxed);
    if (reserved >= static_cast<std::uint64_t>(no_uno)) {
      return std::unexpected(make_error_code(errc::too_many_uris));
    }
    const uno id = static_cast<uno>(reserved);

    shard.parts.push_back(detail::uri_parts{ kind, std::string{ text }, std::string{ org }, std::string{ path }, id });

    // Keep the deque and index consistent if allocating the index entry throws.
    struct rollback_on_failure {
      std::deque<detail::uri_parts>& parts;
      bool active = true;
      ~rollback_on_failure() {
        if (active) {
          parts.pop_back();
        }
      }
    } rollback{ shard.parts };

    const auto [position, inserted] =
        shard.index.emplace(registration_key{ shard.parts.back().text, hash }, &shard.parts.back());
    if (!inserted) {
      // Defensive: the exclusive lock plus the re-check above make this
      // unreachable. The guard removes the duplicate appended URI.
      return position->second;
    }

    rollback.active = false;
    return &shard.parts.back();
  }

private:
  /**
   * @brief Find registered parts in one shard.
   *
   * The caller must hold @p shard's mutex in shared or exclusive mode; this
   * helper takes no lock, so regist() can use it both for the shared-lock fast
   * path and for the exclusive recheck.
   *
   * @param shard Shard to search
   * @param key Lookup key whose hash routed the text to @p shard
   * @return Registered parts, or nullptr when the text is absent
   */
  [[nodiscard]] static registration find_in_shard(const uri_registry_shard& shard, const registration_key& key) {
    const auto found = shard.index.find(key);
    return found == shard.index.end() ? nullptr : found->second;
  }

  std::array<uri_registry_shard, k_shard_count> shards_;

  // Process-wide dense id source and the only shared state the write path
  // touches. Reads never load it; writes pay one atomic RMW per registration so
  // consumer tables keyed by uno keep a compact key space. The counter is wider
  // than uno so it cannot wrap before the uno space is exhausted.
  std::atomic<std::uint64_t> next_uno_{ 0 };
};

uri_registry& registry() {
  static uri_registry instance;
  return instance;
}

} // namespace

uri::uri(const detail::uri_parts* parts, resource::uno id) noexcept : parts_{ parts }, uno_{ id } {}

bool uri::is_valid() const noexcept { return parts_ != nullptr; }

uri::operator bool() const noexcept { return is_valid(); }

resource::kind uri::kind() const noexcept { return parts_ != nullptr ? parts_->kind : resource::kind::undefined; }

std::string_view uri::org() const noexcept {
  return parts_ != nullptr ? std::string_view{ parts_->org } : std::string_view{};
}

std::string_view uri::path() const noexcept {
  return parts_ != nullptr ? std::string_view{ parts_->path } : std::string_view{};
}

std::string_view uri::text() const noexcept {
  return parts_ != nullptr ? std::string_view{ parts_->text } : std::string_view{};
}

std::string uri::to_string() const { return std::string{ text() }; }

bool operator==(uri lhs, uri rhs) noexcept { return lhs.parts_ == rhs.parts_; }

std::expected<uri, std::error_code> make_uri(std::string_view text) {
  const auto syntax = detail::parse_uri_syntax(text);
  if (!syntax.has_value()) {
    return std::unexpected(make_error_code(syntax.error()));
  }

  const auto registered = registry().regist(syntax->kind, text, syntax->org, syntax->path);
  if (!registered.has_value()) {
    return std::unexpected(registered.error());
  }

  const detail::uri_parts* parts = *registered;
  return uri{ parts, parts->id };
}

uri must_make_uri(std::string_view text) {
  auto result = make_uri(text);
  if (!result.has_value()) {
    throw std::system_error{ result.error() };
  }
  return *result;
}

std::size_t uri_registry_size() noexcept { return registry().size(); }

namespace detail {

uri make_uri_from_parts(resource::kind kind, std::string_view text, std::string_view org, std::string_view path) {
  const auto registered = registry().regist(kind, text, org, path);
  if (!registered.has_value()) {
    throw std::system_error{ registered.error() };
  }

  const uri_parts* parts = *registered;
  return uri{ parts, parts->id };
}

} // namespace detail

} // namespace resource
} // namespace cyberverse
