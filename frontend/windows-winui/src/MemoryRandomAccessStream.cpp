// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/winui/MemoryRandomAccessStream.h>

#include <ao/windows/MemoryStreamStorage.h>

#include <objidl.h>
#include <shcore.h>
#include <windows.h>
#include <winrt/base.h>

#include <cstddef>
#include <span>
#include <utility>

namespace ao::winui
{
  PreparedMemoryRandomAccessStream prepareMemoryRandomAccessStream(std::span<std::byte const> const bytes)
  {
    auto prepared = PreparedMemoryRandomAccessStream{};
    winrt::check_hresult(windows::prepareMemoryStream(bytes, prepared._storage));
    return prepared;
  }

  winrt::Windows::Storage::Streams::IRandomAccessStream makeMemoryRandomAccessStream(
    PreparedMemoryRandomAccessStream prepared)
  {
    auto stream = winrt::com_ptr<IStream>{};
    winrt::check_hresult(windows::makeMemoryStream(std::move(prepared._storage), stream.put()));
    auto randomAccessStream = winrt::Windows::Storage::Streams::IRandomAccessStream{nullptr};
    winrt::check_hresult(
      ::CreateRandomAccessStreamOverStream(stream.get(),
                                           BSOS_DEFAULT,
                                           winrt::guid_of<winrt::Windows::Storage::Streams::IRandomAccessStream>(),
                                           winrt::put_abi(randomAccessStream)));
    return randomAccessStream;
  }
} // namespace ao::winui
