// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#pragma push_macro("GetCurrentTime")
// clang-format off
#include <windows.h>
#include <objidl.h>
// clang-format on
#pragma pop_macro("GetCurrentTime")

#include <cstddef>
#include <span>

namespace ao::windows
{
  // Owns one moveable HGLOBAL byte stream so that allocation and copy can run on
  // a worker while the ABI stream is created by its owner. It keeps the byte
  // count, because GlobalSize() may round the allocation up.
  class PreparedMemoryStream final
  {
  public:
    PreparedMemoryStream() = default;
    ~PreparedMemoryStream();

    PreparedMemoryStream(PreparedMemoryStream const&) = delete;
    PreparedMemoryStream& operator=(PreparedMemoryStream const&) = delete;
    PreparedMemoryStream(PreparedMemoryStream&& other) noexcept;
    PreparedMemoryStream& operator=(PreparedMemoryStream&& other) noexcept;
    explicit operator bool() const noexcept { return _handle != nullptr; }

  private:
    PreparedMemoryStream(void* handle, std::size_t size) noexcept
      : _handle{handle}, _size{size}
    {
    }

    void* release() noexcept;
    void reset() noexcept;

    void* _handle = nullptr;
    std::size_t _size = 0;

    friend HRESULT prepareMemoryStream(std::span<std::byte const> bytes, PreparedMemoryStream& prepared) noexcept;
    friend HRESULT makeMemoryStream(PreparedMemoryStream prepared, IStream** stream) noexcept;
  };

  // Copies bytes into fresh moveable storage. Empty bytes prepare an empty
  // stream and succeed; on failure prepared is left unchanged.
  HRESULT prepareMemoryStream(std::span<std::byte const> bytes, PreparedMemoryStream& prepared) noexcept;

  // Transfers prepared storage to the ABI stream on success and frees it on
  // failure. The stream is exactly as long as the prepared bytes; empty
  // prepared storage yields an empty stream.
  HRESULT makeMemoryStream(PreparedMemoryStream prepared, IStream** stream) noexcept;
} // namespace ao::windows
