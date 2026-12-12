// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/windows/MemoryStreamStorage.h>

#pragma push_macro("GetCurrentTime")
#include <unknwn.h>
#pragma pop_macro("GetCurrentTime")

#include <winrt/Windows.Storage.Streams.h>

#include <cstddef>
#include <span>

namespace ao::winui
{
  // Keeps the WinUI projection out of the ABI-only prepared storage.
  class PreparedMemoryRandomAccessStream final
  {
  public:
    PreparedMemoryRandomAccessStream() = default;
    ~PreparedMemoryRandomAccessStream() = default;
    PreparedMemoryRandomAccessStream(PreparedMemoryRandomAccessStream const&) = delete;
    PreparedMemoryRandomAccessStream& operator=(PreparedMemoryRandomAccessStream const&) = delete;
    PreparedMemoryRandomAccessStream(PreparedMemoryRandomAccessStream&&) noexcept = default;
    PreparedMemoryRandomAccessStream& operator=(PreparedMemoryRandomAccessStream&&) noexcept = default;
    explicit operator bool() const noexcept { return static_cast<bool>(_storage); }

  private:
    windows::PreparedMemoryStream _storage;

    friend PreparedMemoryRandomAccessStream prepareMemoryRandomAccessStream(std::span<std::byte const> bytes);
    friend winrt::Windows::Storage::Streams::IRandomAccessStream makeMemoryRandomAccessStream(
      PreparedMemoryRandomAccessStream prepared);
  };

  PreparedMemoryRandomAccessStream prepareMemoryRandomAccessStream(std::span<std::byte const> bytes);
  winrt::Windows::Storage::Streams::IRandomAccessStream makeMemoryRandomAccessStream(
    PreparedMemoryRandomAccessStream prepared);
} // namespace ao::winui
