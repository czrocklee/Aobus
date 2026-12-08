// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/utility/Xxh3.h>

#include <boost/unordered/unordered_flat_set.hpp>

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <string_view>
#include <type_traits>

namespace ao::rt::detail
{
  /**
   * A string interned by a StringArena, held as one pointer: the arena stores
   * each string's length just before its bytes, so the handle takes half the
   * space of a string_view. Valid until its arena is cleared or destroyed. A
   * default-constructed handle is the empty string.
   */
  class ArenaString final
  {
  public:
    ArenaString() = default;

    std::string_view view() const noexcept;

    bool empty() const noexcept { return _bytes == nullptr; }

    /// Equal strings from one arena share a handle, so pointer equality avoids reading their bytes.
    std::int32_t compare(ArenaString const other) const noexcept
    {
      return _bytes == other._bytes ? 0 : compareStored(_bytes, other._bytes);
    }

    friend bool operator==(ArenaString const lhs, ArenaString const rhs) noexcept
    {
      return lhs._bytes == rhs._bytes || isEqualStored(lhs._bytes, rhs._bytes);
    }

  private:
    friend class StringArena;

    // stored is the arena's copy, which its length precedes.
    explicit ArenaString(std::string_view const stored) noexcept
      : _bytes{stored.data()}
    {
    }

    // One out-of-line call per distinct-pointer comparison; inlining it would
    // need two view() calls instead.
    static std::int32_t compareStored(char const* lhs, char const* rhs) noexcept;
    static bool isEqualStored(char const* lhs, char const* rhs) noexcept;

    char const* _bytes = nullptr;
  };

  /// XXH3 instead of boost::hash's range hash: interning hashes every candidate
  /// string, and XXH3-64 output is already avalanching, so is_avalanching lets
  /// boost::unordered_flat_set skip its post-mix.
  struct ArenaStringHash final
  {
    using is_avalanching = std::true_type; // NOLINT(readability-identifier-naming) -- boost hash trait name

    std::size_t operator()(std::string_view const str) const noexcept
    {
      return static_cast<std::size_t>(utility::xxh3Hash64(str));
    }
  };

  /**
   * Interning arena for immutable projection strings.
   *
   * intern() returns an ArenaString that stays valid until clear() or destruction. The dedup index stores views
   * into arena bytes, so rehashing never invalidates the strings held by a TrackListProjection.
   */
  class StringArena final
  {
  public:
    StringArena() = default;

    StringArena(StringArena const&) = delete;
    StringArena& operator=(StringArena const&) = delete;
    StringArena(StringArena&&) = delete;
    StringArena& operator=(StringArena&&) = delete;
    ~StringArena() = default;

    /**
     * Stable handle to the stored copy; equal inputs return the same handle.
     * @pre @p str is shorter than 4 GiB.
     */
    ArenaString intern(std::string_view str);

    /** Drop all interned strings and invalidate every previously returned handle. */
    void clear();

    std::size_t size() const noexcept { return _index.size(); }
    std::size_t allocatedBytes() const noexcept { return _upstream.allocatedBytes(); }
    bool empty() const noexcept { return _index.empty(); }

  private:
    class CountingMemoryResource final : public std::pmr::memory_resource
    {
    public:
      std::size_t allocatedBytes() const noexcept { return _allocatedBytes; }

    private:
      void* do_allocate(std::size_t bytes, std::size_t alignment) override;
      void do_deallocate(void* ptr, std::size_t bytes, std::size_t alignment) override;
      bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override;

      std::pmr::memory_resource* _resource = std::pmr::get_default_resource();
      std::size_t _allocatedBytes = 0;
    };

    // Declared before the arena and index so it outlives both. The index only holds views
    // into arena-owned blocks, while the counting upstream tracks those blocks for rebase
    // decisions without approximating from string lengths.
    CountingMemoryResource _upstream;
    std::pmr::monotonic_buffer_resource _resource{&_upstream};
    boost::unordered_flat_set<std::string_view, ArenaStringHash> _index;
  };
} // namespace ao::rt::detail
