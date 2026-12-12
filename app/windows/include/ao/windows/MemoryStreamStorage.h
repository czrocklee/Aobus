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
  // a worker while the ABI stream is created by its owner.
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
    explicit PreparedMemoryStream(void* handle) noexcept
      : _handle{handle}
    {
    }

    void* release() noexcept;
    void reset() noexcept;

    void* _handle = nullptr;

    friend HRESULT prepareMemoryStream(std::span<std::byte const> bytes, PreparedMemoryStream& prepared) noexcept;
    friend HRESULT makeMemoryStream(PreparedMemoryStream prepared, IStream** stream) noexcept;
  };

  // Copies bytes into fresh moveable storage. Empty bytes prepare an empty
  // stream and succeed; on failure prepared is left unchanged.
  HRESULT prepareMemoryStream(std::span<std::byte const> bytes, PreparedMemoryStream& prepared) noexcept;

  // Transfers prepared storage to the ABI stream on success and frees it on
  // failure. Empty prepared storage yields an empty stream.
  HRESULT makeMemoryStream(PreparedMemoryStream prepared, IStream** stream) noexcept;
} // namespace ao::windows
