// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Contract.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <new>

namespace ao::utility
{
  /// Alignment that keeps an object off every cache line another object uses:
  /// 128 bytes covers 128-byte lines and the adjacent-line prefetch that pairs
  /// 64-byte lines.
  inline constexpr std::size_t kCacheLineIsolationBytes = 128;

  /**
   * Holds a value on cache lines that no other object shares.
   *
   * Use it for state that several threads write at once, one object each, such
   * as the per-chunk state of a partitioned computation. Objects placed side by
   * side would share a cache line, which then moves between those threads on
   * every write. The alignment also rounds the size up, so array elements stay
   * apart as well.
   */
  template<typename T>
  struct alignas(kCacheLineIsolationBytes) CacheLineIsolated final
  {
    T value;
  };

  /**
   * Allocates arrays that share no cache line with any other allocation.
   *
   * Use it for a heap array that one thread writes while other threads write
   * theirs, such as a partitioned computation's per-chunk array of
   * accumulators: the general-purpose allocator may place two threads' arrays
   * side by side. The array is isolated as a whole, so its elements stay packed
   * together rather than padded apart as CacheLineIsolated elements would be.
   * An array of a type aligned beyond kCacheLineIsolationBytes starts on that
   * type's alignment instead. The type is not final, so a container can derive
   * from it to store it in no space.
   */
  template<typename T>
  struct CacheLineIsolatedAllocator
  {
    using value_type = T;

    CacheLineIsolatedAllocator() = default;

    template<typename U>
    constexpr explicit(false) CacheLineIsolatedAllocator(CacheLineIsolatedAllocator<U> const& /*other*/) noexcept
    {
    }

    /// Containers reject larger sizes themselves, before allocate() rounds them up.
    // NOLINTNEXTLINE(readability-identifier-naming): std::allocator_traits looks up this standard name.
    static constexpr std::size_t max_size() noexcept
    {
      return (std::numeric_limits<std::size_t>::max() - kAlignment) / sizeof(T);
    }

    /// @pre @p count <= max_size().
    T* allocate(std::size_t const count)
    {
      AO_EXPECTS(count <= max_size());
      return static_cast<T*>(::operator new(isolatedBytes(count), std::align_val_t{kAlignment}));
    }

    // The unsized form also builds with -fno-sized-deallocation.
    void deallocate(T* const pointer, std::size_t const /*count*/) noexcept
    {
      ::operator delete(pointer, std::align_val_t{kAlignment});
    }

    bool operator==(CacheLineIsolatedAllocator const&) const noexcept = default;

  private:
    // Alignments are powers of two, so the larger one is an isolation boundary
    // as well.
    static constexpr std::size_t kAlignment = std::max(kCacheLineIsolationBytes, alignof(T));

    // Rounding the size up keeps the array's last line free of the next
    // allocation as well.
    static constexpr std::size_t isolatedBytes(std::size_t const count) noexcept
    {
      return ((count * sizeof(T)) + kAlignment - 1) / kAlignment * kAlignment;
    }
  };
} // namespace ao::utility
