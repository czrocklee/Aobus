// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/projection/StringArena.h"

#include <ao/Contract.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

namespace ao::rt::detail
{
  namespace
  {
    // A null handle is the empty string; its length word does not exist.
    std::string_view storedView(char const* const bytes) noexcept
    {
      if (bytes != nullptr)
      {
        std::uint32_t size = 0;
        std::memcpy(&size, bytes - sizeof(size), sizeof(size));
        return {bytes, size};
      }

      return {};
    }
  } // namespace

  std::string_view ArenaString::view() const noexcept
  {
    return storedView(_bytes);
  }

  bool ArenaString::isEqualStored(char const* const lhs, char const* const rhs) noexcept
  {
    return storedView(lhs) == storedView(rhs);
  }

  std::int32_t ArenaString::compareStored(char const* const lhs, char const* const rhs) noexcept
  {
    return storedView(lhs).compare(storedView(rhs));
  }

  ArenaString StringArena::intern(std::string_view str)
  {
    if (str.empty())
    {
      return {};
    }

    if (auto const it = _index.find(str); it != _index.end())
    {
      return ArenaString{*it};
    }

    AO_EXPECTS(str.size() <= std::numeric_limits<std::uint32_t>::max());
    auto const size = static_cast<std::uint32_t>(str.size());
    auto* const mem = static_cast<char*>(_resource.allocate(sizeof(size) + str.size(), alignof(char)));
    std::memcpy(mem, &size, sizeof(size));
    auto* const bytes = mem + sizeof(size);
    std::memcpy(bytes, str.data(), str.size());
    auto const stored = std::string_view{bytes, str.size()};
    _index.insert(stored);
    return ArenaString{stored};
  }

  void StringArena::clear()
  {
    _index.clear();
    _resource.release();
  }

  void* StringArena::CountingMemoryResource::do_allocate(std::size_t bytes, std::size_t alignment)
  {
    auto* const result = _resource->allocate(bytes, alignment);
    _allocatedBytes += bytes;
    return result;
  }

  void StringArena::CountingMemoryResource::do_deallocate(void* ptr, std::size_t bytes, std::size_t alignment)
  {
    _resource->deallocate(ptr, bytes, alignment);
    _allocatedBytes -= bytes;
  }

  bool StringArena::CountingMemoryResource::do_is_equal(std::pmr::memory_resource const& other) const noexcept
  {
    return this == &other;
  }
} // namespace ao::rt::detail
